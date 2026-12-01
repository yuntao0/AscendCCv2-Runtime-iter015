// Copyright (c) 2026 Huawei Technologies Co., Ltd.
// Licensed under CANN Open Software License Agreement Version 2.0.
#ifndef CCE_RUNTIME_SECURE_DMA_LARGE_STORAGE_H
#define CCE_RUNTIME_SECURE_DMA_LARGE_STORAGE_H
#include "secure_dma_large_frame.h"
#include "secure_dma_runtime.h"
#include "drv/driver.hpp"
#include <algorithm>
#include <cstring>

namespace secure_dma {
// Request-owned storage only. No queue, worker, stream cache or replay state lives here.
class LargeCopyStorage final {
public:
    LargeCopyStorage(cce::runtime::Driver* driver, std::uint32_t device, std::uint64_t serial)
        : driver_(driver), device_(device), transport_(driver, serial)
    {}
    ~LargeCopyStorage() { Release(false); }
    LargeCopyStorage(const LargeCopyStorage&) = delete;
    LargeCopyStorage& operator=(const LargeCopyStorage&) = delete;

    bool Allocate(
        const TransferPlan& plan, std::uint64_t sliceBytes, std::uint64_t count, std::size_t deviceSlots,
        std::size_t hostSlots)
    {
        capacity_ = large::FrameSize(sliceBytes);
        if (!driver_ || deviceBase_ || hostBase_ || !capacity_ || !count || !deviceSlots || !hostSlots ||
            !plan.totalLength || !plan.srcAddr || !plan.dstAddr ||
            (plan.direction != Direction::kH2D && plan.direction != Direction::kD2H) ||
            plan.totalLength > UINTPTR_MAX || plan.srcAddr > UINTPTR_MAX - (plan.totalLength - 1U) ||
            plan.dstAddr > UINTPTR_MAX - (plan.totalLength - 1U) ||
            count != 1U + (plan.totalLength - 1U) / sliceBytes || capacity_ > (SIZE_MAX - 63U) / deviceSlots ||
            capacity_ > (SIZE_MAX - 63U) / hostSlots ||
            count > (SIZE_MAX - 63U - deviceSlots * capacity_) / sizeof(LargeCopyDescriptor)) {
            return false;
        }
        const auto metadataBytes = count * sizeof(LargeCopyDescriptor);
        if (driver_->DevMemAlloc(&deviceBase_, metadataBytes + deviceSlots * capacity_ + 63U, RT_MEMORY_HBM, device_) !=
                RT_ERROR_NONE ||
            !deviceBase_ || driver_->HostMemAlloc(&hostBase_, hostSlots * capacity_ + 63U, device_) != RT_ERROR_NONE ||
            !hostBase_) {
            return false;
        }
        if (reinterpret_cast<std::uintptr_t>(deviceBase_) > UINTPTR_MAX - 63U ||
            reinterpret_cast<std::uintptr_t>(hostBase_) > UINTPTR_MAX - 63U) {
            return false;
        }
        address_ = (reinterpret_cast<std::uintptr_t>(deviceBase_) + 63U) & ~std::uintptr_t(63U);
        slots_ = address_ + metadataBytes;
        hosts_ = (reinterpret_cast<std::uintptr_t>(hostBase_) + 63U) & ~std::uintptr_t(63U);
        // Before activation the first Host frame is free scratch. Even the shortest aligned frame
        // holds one descriptor; batches never exceed a frame or require an O(count) Host array.
        const auto batchCapacity = capacity_ / sizeof(LargeCopyDescriptor);
        HostNonceSource nonces;
        for (std::uint64_t first = 0; first < count;) {
            const auto batch = std::min(count - first, batchCapacity);
            auto* scratch = static_cast<std::uint8_t*>(HostFrame(0));
            for (std::uint64_t j = 0; j < batch; ++j) {
                const auto i = first + j;
                const auto length = std::min(sliceBytes, plan.totalLength - i * sliceBytes);
                LargeCopyDescriptor ctrl{};
                ctrl.magic = kLargeMagic;
                ctrl.direction = static_cast<std::uint32_t>(plan.direction);
                ctrl.deviceAddr = (plan.direction == Direction::kH2D ? plan.dstAddr : plan.srcAddr) + i * sliceBytes;
                ctrl.deviceSlotAddr = DeviceFrame(i % deviceSlots);
                ctrl.totalLength = static_cast<std::uint32_t>(length);
                ctrl.frameLength = static_cast<std::uint32_t>(large::FrameSize(length));
                ctrl.tag = Address(i);
                ctrl.round = 1U;
                ctrl.state = large::kCopyBlocked;
                if (plan.direction == Direction::kD2H && !nonces.Next(ctrl.nonce)) {
                    return false;
                }
                std::memcpy(scratch + j * sizeof(ctrl), &ctrl, sizeof(ctrl));
            }
            if (!transport_.ToDevice(Address(first), scratch, batch * sizeof(LargeCopyDescriptor))) {
                return false;
            }
            first += batch;
        }
        return true;
    }
    std::uint64_t Address(std::uint64_t i = 0) const { return address_ + i * sizeof(LargeCopyDescriptor); }
    std::uint64_t DeviceFrame(std::uint64_t i) const { return slots_ + i * capacity_; }
    void* HostFrame(std::uint64_t i) const { return reinterpret_cast<void*>(hosts_ + i * capacity_); }
    void Release(bool quarantine)
    {
        if (hostBase_) {
            (void)driver_->HostMemFree(hostBase_);
            hostBase_ = nullptr;
        }
        if (deviceBase_) {
            if (!quarantine) {
                (void)driver_->DevMemFree(deviceBase_, device_);
            }
            // Unproven Device allocation belongs to driver reset. Never free a derived slot address.
            deviceBase_ = nullptr;
        }
    }

private:
    cce::runtime::Driver* driver_;
    std::uint32_t device_;
    RuntimeTransport transport_;
    void* deviceBase_ = nullptr;
    void* hostBase_ = nullptr;
    std::uint64_t address_ = 0, slots_ = 0, hosts_ = 0, capacity_ = 0;
};
} // namespace secure_dma
#endif
