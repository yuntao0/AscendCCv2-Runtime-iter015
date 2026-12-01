// Copyright (c) 2026 Huawei Technologies Co., Ltd.
// Licensed under CANN Open Software License Agreement Version 2.0; see LICENSE.
#ifndef SECURE_DMA_LARGE_PROTOCOL_H
#define SECURE_DMA_LARGE_PROTOCOL_H
#include "secure_dma_protocol.h"

namespace secure_dma {
constexpr std::uint32_t kLargeMagic = 0x4c473135U;
// One descriptor is retained across serialized executions. Only Device business
// memory is named here; Host business pointers never enter the wire contract.
// Completion publication is the Device's last request-owned memory access.
struct alignas(64) LargeCopyDescriptor {
    std::uint32_t magic;
    std::uint32_t direction;
    std::uint64_t deviceAddr;
    std::uint64_t deviceSlotAddr;
    std::uint32_t totalLength;
    std::uint32_t frameLength;
    std::uint8_t nonce[kNonceBytes];
    std::int32_t status; // Host abort only; Device result is packed in state.
    std::uint64_t tag;
    std::uint64_t round; // Next expected execution; initialized to 1.
    std::uint64_t state;
    std::uint8_t padding[56];
};
static_assert(sizeof(LargeCopyDescriptor) == 128U, "large descriptor size");
static_assert(alignof(LargeCopyDescriptor) == 64U, "large descriptor alignment");
static_assert(offsetof(LargeCopyDescriptor, magic) == 0U, "large magic offset");
static_assert(offsetof(LargeCopyDescriptor, direction) == 4U, "large direction offset");
static_assert(offsetof(LargeCopyDescriptor, deviceAddr) == 8U, "large business address offset");
static_assert(offsetof(LargeCopyDescriptor, deviceSlotAddr) == 16U, "large slot offset");
static_assert(offsetof(LargeCopyDescriptor, totalLength) == 24U, "large length offset");
static_assert(offsetof(LargeCopyDescriptor, frameLength) == 28U, "large frame length offset");
static_assert(offsetof(LargeCopyDescriptor, nonce) == 32U, "large nonce offset");
static_assert(offsetof(LargeCopyDescriptor, status) == 44U, "large abort offset");
static_assert(offsetof(LargeCopyDescriptor, tag) == 48U, "large tag offset");
static_assert(offsetof(LargeCopyDescriptor, round) == 56U, "large round offset");
static_assert(offsetof(LargeCopyDescriptor, state) == 64U, "large state offset");
static_assert(offsetof(LargeCopyDescriptor, padding) == 72U, "large padding offset");
namespace large {
constexpr std::uint64_t kCopyBlocked = 0ULL;
constexpr std::uint64_t kCopyReady = 1ULL;
constexpr std::uint64_t kCopyComplete = 2ULL;

constexpr std::uint64_t CompletionWord(const std::int32_t status)
{
    return (static_cast<std::uint64_t>(static_cast<std::uint32_t>(status)) << 32U) | kCopyComplete;
}
constexpr bool IsComplete(const std::uint64_t word)
{
    return static_cast<std::uint32_t>(word) == kCopyComplete;
}
constexpr std::int32_t CompletionStatus(const std::uint64_t word)
{
    const auto status = static_cast<std::uint32_t>(word >> 32U);
    return status <= INT32_MAX ? static_cast<std::int32_t>(status)
                              : -1 - static_cast<std::int32_t>(UINT32_MAX - status);
}

} // namespace large
} // namespace secure_dma
#endif
