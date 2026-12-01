// Copyright (c) 2026 Huawei Technologies Co., Ltd.
// Licensed under CANN Open Software License Agreement Version 2.0; see LICENSE.
#ifndef SECURE_DMA_SMALL_EAGER_PROTOCOL_H
#define SECURE_DMA_SMALL_EAGER_PROTOCOL_H
#include "secure_dma_protocol.h"
namespace secure_dma {
constexpr std::uint32_t kSmallEagerMagic = 0x45533135U;
constexpr std::uint32_t kSmallEmpty = 0U;
constexpr std::uint32_t kSmallFull = 1U;
constexpr std::uint64_t PackSmallCompletion(std::uint32_t phase, std::int32_t status)
{
    return (static_cast<std::uint64_t>(static_cast<std::uint32_t>(status)) << 32U) | phase;
}
constexpr std::uint32_t SmallPhase(std::uint64_t word) { return static_cast<std::uint32_t>(word); }
constexpr std::int32_t SmallStatus(std::uint64_t word)
{
    const auto status = static_cast<std::uint32_t>(word >> 32U);
    return status <= INT32_MAX ? static_cast<std::int32_t>(status) :
                                 -1 - static_cast<std::int32_t>(UINT32_MAX - status);
}
// One eager execution, one CTR1 slot. The second cache line carries only completion.
struct alignas(64) EagerSmallDescriptor {
    std::uint32_t magic;
    std::uint32_t direction;
    std::uint64_t deviceAddr;
    std::uint64_t deviceSlotAddr;
    std::uint32_t totalLength;
    std::int32_t abortStatus;
    std::uint8_t d2hNonce[kNonceBytes];
    std::uint8_t reserved[20];
    std::uint64_t stateAndResult;
    std::uint8_t padding[56];
};
static_assert(sizeof(EagerSmallDescriptor) == 128U, "eager descriptor size");
static_assert(alignof(EagerSmallDescriptor) == 64U, "eager descriptor alignment");
static_assert(offsetof(EagerSmallDescriptor, magic) == 0U, "eager magic offset");
static_assert(offsetof(EagerSmallDescriptor, direction) == 4U, "eager direction offset");
static_assert(offsetof(EagerSmallDescriptor, deviceAddr) == 8U, "eager deviceAddr offset");
static_assert(offsetof(EagerSmallDescriptor, deviceSlotAddr) == 16U, "eager deviceSlotAddr offset");
static_assert(offsetof(EagerSmallDescriptor, totalLength) == 24U, "eager totalLength offset");
static_assert(offsetof(EagerSmallDescriptor, abortStatus) == 28U, "eager abortStatus offset");
static_assert(offsetof(EagerSmallDescriptor, d2hNonce) == 32U, "eager d2hNonce offset");
static_assert(offsetof(EagerSmallDescriptor, reserved) == 44U, "eager reserved offset");
static_assert(offsetof(EagerSmallDescriptor, stateAndResult) == 64U, "eager stateAndResult offset");
static_assert(offsetof(EagerSmallDescriptor, padding) == 72U, "eager padding offset");
} // namespace secure_dma
#endif
