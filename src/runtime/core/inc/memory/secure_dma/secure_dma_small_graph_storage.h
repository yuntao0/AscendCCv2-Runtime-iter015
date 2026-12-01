// Copyright (c) 2026 Huawei Technologies Co., Ltd.
#ifndef SECURE_DMA_SMALL_GRAPH_STORAGE_H
#define SECURE_DMA_SMALL_GRAPH_STORAGE_H
#include "secure_dma_small_graph_frame.h"
#include "secure_dma_runtime.h"
#include "drv/driver.hpp"
namespace secure_dma {
class SmallGraphStorage final {
public:
    SmallGraphStorage(cce::runtime::Driver* driver, std::uint32_t device, std::uint64_t serial)
        : driver_(driver), device_(device), transport_(driver, serial)
    {}
    ~SmallGraphStorage() { Release(false); }
    SmallGraphStorage(const SmallGraphStorage&) = delete;
    SmallGraphStorage& operator=(const SmallGraphStorage&) = delete;
    bool Allocate(const TransferPlan& plan)
    {
        const auto wire = small_graph::FrameSize(plan.totalLength);
        if (!driver_ || deviceBase_ || hostBase_ || wire == 0U ||
            driver_->DevMemAlloc(&deviceBase_, sizeof(SmallGraphDescriptor) + wire + 63U, RT_MEMORY_HBM, device_) !=
                RT_ERROR_NONE ||
            !deviceBase_ || driver_->HostMemAlloc(&hostBase_, wire + 63U, device_) != RT_ERROR_NONE || !hostBase_ ||
            reinterpret_cast<std::uintptr_t>(deviceBase_) > UINTPTR_MAX - 63U ||
            reinterpret_cast<std::uintptr_t>(hostBase_) > UINTPTR_MAX - 63U) {
            return false;
        }
        address_ = (reinterpret_cast<std::uintptr_t>(deviceBase_) + 63U) & ~std::uintptr_t(63U);
        host_ = (reinterpret_cast<std::uintptr_t>(hostBase_) + 63U) & ~std::uintptr_t(63U);
        SmallGraphDescriptor ctrl{};
        ctrl.magic = kSmallGraphMagic;
        ctrl.direction = static_cast<std::uint32_t>(plan.direction);
        ctrl.deviceAddr = plan.direction == Direction::kH2D ? plan.dstAddr : plan.srcAddr;
        ctrl.deviceSlotAddr = DeviceFrame();
        ctrl.totalLength = static_cast<std::uint32_t>(plan.totalLength);
        ctrl.frameLength = static_cast<std::uint32_t>(wire);
        ctrl.tag = address_;
        ctrl.round = 1;
        ctrl.state = small_graph::kCopyBlocked;
        HostNonceSource nonces;
        return (plan.direction != Direction::kD2H || nonces.Next(ctrl.nonce)) &&
               transport_.ToDevice(address_, &ctrl, sizeof(ctrl));
    }
    std::uint64_t Address() const { return address_; }
    std::uint64_t DeviceFrame() const { return address_ + sizeof(SmallGraphDescriptor); }
    void* HostFrame() const { return reinterpret_cast<void*>(host_); }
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
            deviceBase_ = nullptr;
        }
    }

private:
    cce::runtime::Driver* driver_;
    std::uint32_t device_;
    RuntimeTransport transport_;
    void* deviceBase_ = nullptr;
    void* hostBase_ = nullptr;
    std::uint64_t address_ = 0, host_ = 0;
};
} // namespace secure_dma
#endif
