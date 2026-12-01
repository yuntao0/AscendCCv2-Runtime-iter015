// Copyright (c) 2026 Huawei Technologies Co., Ltd.
// Licensed under CANN Open Software License Agreement Version 2.0; see LICENSE.
#ifndef SECURE_DMA_SMALL_GRAPH_PROTOCOL_H
#define SECURE_DMA_SMALL_GRAPH_PROTOCOL_H
#include "secure_dma_protocol.h"

namespace secure_dma {
constexpr std::uint32_t kSmallGraphMagic = 0x47533135U;
// One descriptor is retained across serialized executions. Only Device business
// memory is named here; Host business pointers never enter the wire contract.
// Completion publication is the Device's last request-owned memory access.
struct alignas(64) SmallGraphDescriptor {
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
static_assert(sizeof(SmallGraphDescriptor) == 128U, "small_graph descriptor size");
static_assert(alignof(SmallGraphDescriptor) == 64U, "small_graph descriptor alignment");
static_assert(offsetof(SmallGraphDescriptor, magic) == 0U, "small_graph magic offset");
static_assert(offsetof(SmallGraphDescriptor, direction) == 4U, "small_graph direction offset");
static_assert(offsetof(SmallGraphDescriptor, deviceAddr) == 8U, "small_graph business address offset");
static_assert(offsetof(SmallGraphDescriptor, deviceSlotAddr) == 16U, "small_graph slot offset");
static_assert(offsetof(SmallGraphDescriptor, totalLength) == 24U, "small_graph length offset");
static_assert(offsetof(SmallGraphDescriptor, frameLength) == 28U, "small_graph frame length offset");
static_assert(offsetof(SmallGraphDescriptor, nonce) == 32U, "small_graph nonce offset");
static_assert(offsetof(SmallGraphDescriptor, status) == 44U, "small_graph abort offset");
static_assert(offsetof(SmallGraphDescriptor, tag) == 48U, "small_graph tag offset");
static_assert(offsetof(SmallGraphDescriptor, round) == 56U, "small_graph round offset");
static_assert(offsetof(SmallGraphDescriptor, state) == 64U, "small_graph state offset");
static_assert(offsetof(SmallGraphDescriptor, padding) == 72U, "small_graph padding offset");
namespace small_graph {
constexpr std::uint64_t kCopyBlocked = 0ULL;
constexpr std::uint64_t kCopyReady = 1ULL;
constexpr std::uint64_t kCopyComplete = 2ULL;

constexpr std::uint64_t CompletionWord(const std::int32_t status)
{
    return (static_cast<std::uint64_t>(static_cast<std::uint32_t>(status)) << 32U) | kCopyComplete;
}
constexpr bool IsComplete(const std::uint64_t word) { return static_cast<std::uint32_t>(word) == kCopyComplete; }
constexpr std::int32_t CompletionStatus(const std::uint64_t word)
{
    const auto status = static_cast<std::uint32_t>(word >> 32U);
    return status <= INT32_MAX ? static_cast<std::int32_t>(status) :
                                 -1 - static_cast<std::int32_t>(UINT32_MAX - status);
}

} // namespace small_graph
} // namespace secure_dma
#endif
