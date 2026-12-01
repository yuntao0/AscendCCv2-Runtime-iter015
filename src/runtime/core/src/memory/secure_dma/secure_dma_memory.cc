// Copyright (c) 2026 Huawei Technologies Co., Ltd.
// Licensed under CANN Open Software License Agreement Version 2.0.
#include "memory/secure_dma/secure_dma_runtime.h"
#include "memory/secure_dma/secure_dma_log.h"
#include "base.hpp"
#include "drv/driver.hpp"
namespace secure_dma {
using cce::runtime::Driver;
/* ------------------------------------------------------------------------------------ transport */

RuntimeTransport::RuntimeTransport(Driver* const driver, const std::uint64_t serial) : driver_(driver), serial_(serial)
{}

bool RuntimeTransport::ToDevice(const std::uint64_t deviceAddr, const void* const hostSource, const std::size_t length)
{
    if ((driver_ == nullptr) || (hostSource == nullptr) || (length == 0U)) {
        return false;
    }
    const rtError_t error = driver_->MemCopySync(
        reinterpret_cast<void*>(static_cast<std::uintptr_t>(deviceAddr)), length, hostSource, length,
        RT_MEMCPY_HOST_TO_DEVICE);
    if (error != RT_ERROR_NONE) {
        RT_LOG(
            RT_LOG_ERROR, "Secure DMA H2D control copy failed, xfer=%llu addr=%#llx len=%zu retCode=%#x.",
            static_cast<unsigned long long>(serial_), static_cast<unsigned long long>(deviceAddr), length,
            static_cast<uint32_t>(error));
        return false;
    }
    return true;
}

bool RuntimeTransport::FromDevice(void* const hostDest, const std::uint64_t deviceAddr, const std::size_t length)
{
    if ((driver_ == nullptr) || (hostDest == nullptr) || (length == 0U)) {
        return false;
    }
    const rtError_t error = driver_->MemCopySync(
        hostDest, length, reinterpret_cast<const void*>(static_cast<std::uintptr_t>(deviceAddr)), length,
        RT_MEMCPY_DEVICE_TO_HOST);
    if (error != RT_ERROR_NONE) {
        RT_LOG(
            RT_LOG_ERROR, "Secure DMA D2H control copy failed, xfer=%llu addr=%#llx len=%zu retCode=%#x.",
            static_cast<unsigned long long>(serial_), static_cast<unsigned long long>(deviceAddr), length,
            static_cast<uint32_t>(error));
        return false;
    }
    return true;
}

} // namespace secure_dma
