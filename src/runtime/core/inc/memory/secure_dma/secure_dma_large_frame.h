// Copyright (c) 2026 Huawei Technologies Co., Ltd.
// Licensed under CANN Open Software License Agreement Version 2.0; see LICENSE.
#ifndef SECURE_DMA_LARGE_FRAME_H
#define SECURE_DMA_LARGE_FRAME_H
#include "secure_dma_crypto.h"
#include "secure_dma_large_protocol.h"

namespace secure_dma {
namespace large {
constexpr std::uint32_t kFrameMagic = 0x46524d31U;
constexpr std::uint16_t kFrameVersion = 1U;
constexpr std::uint32_t kFrameAlignment = 64U;
constexpr std::uint32_t kFramePrefixSize = 24U;
constexpr std::uint32_t kFrameHeaderSize = 64U;
constexpr std::uint64_t kMaxFrameSize = 256ULL * 1024ULL * 1024ULL;

struct FramePrefix {
    std::uint64_t tag;
    std::uint64_t round;
    std::uint32_t magic;
    std::uint16_t version;
    std::uint8_t direction;
    std::uint8_t reserved;
};
static_assert(sizeof(FramePrefix) == kFramePrefixSize, "frame prefix size");
static_assert(offsetof(FramePrefix, tag) == 0U, "frame tag offset");
static_assert(offsetof(FramePrefix, round) == 8U, "frame round offset");
static_assert(offsetof(FramePrefix, magic) == 16U, "frame magic offset");
static_assert(offsetof(FramePrefix, version) == 20U, "frame version offset");
static_assert(offsetof(FramePrefix, direction) == 22U, "frame direction offset");
static_assert(offsetof(FramePrefix, reserved) == 23U, "frame reserved offset");
static_assert(kFramePrefixSize + kSlotHeaderSize == kFrameHeaderSize, "aligned ciphertext offset");

inline std::uint64_t FrameSize(const std::uint64_t plainBytes)
{
    if (plainBytes == 0U || plainBytes > kMaxFrameSize - kFrameHeaderSize) {
        return 0U;
    }
    return (plainBytes + kFrameHeaderSize + kFrameAlignment - 1U) &
           ~static_cast<std::uint64_t>(kFrameAlignment - 1U);
}

namespace frame_detail {
inline bool RangeIsSane(const void *address, const std::size_t length)
{
    const auto value = reinterpret_cast<std::uintptr_t>(address);
    return value != 0U && length != 0U && value <= UINTPTR_MAX - (length - 1U);
}
inline bool ArgumentsAreSane(const void *plain, const std::size_t length,
                            const void *frame, const std::size_t frameBytes,
                            const std::uint64_t tag, const std::uint64_t round,
                            const Direction direction)
{
    const auto expected = FrameSize(length);
    return expected != 0U && frameBytes == expected &&
           reinterpret_cast<std::uintptr_t>(frame) % kFrameAlignment == 0U &&
           RangeIsSane(plain, length) && RangeIsSane(frame, frameBytes) &&
           tag != 0U && round != 0U &&
           static_cast<std::uint32_t>(direction) <= static_cast<std::uint32_t>(Direction::kD2H);
}
} // namespace frame_detail

inline std::int32_t FrameSeal(const Key &key, NonceSource &nonces, const void *plain,
                              const std::size_t length, void *frame, const std::size_t capacity,
                              const std::uint64_t tag, const std::uint64_t round, const Direction direction)
{
    if (!frame_detail::ArgumentsAreSane(plain, length, frame, capacity, tag, round, direction)) {
        return kStatusBadArgs;
    }
    auto *bytes = static_cast<std::uint8_t *>(frame);
    std::size_t used = 0U;
    const auto slotBytes = SecureSlotSize(length);
    const auto status = SecureSeal(key, nonces, plain, length, bytes + kFramePrefixSize, slotBytes, &used);
    if (status != kStatusOk) { return status; }
    if (used != slotBytes) { return kStatusInternal; }
    auto *prefix = static_cast<FramePrefix *>(frame);
    prefix->tag = tag;
    prefix->round = round;
    prefix->magic = kFrameMagic;
    prefix->version = kFrameVersion;
    prefix->direction = static_cast<std::uint8_t>(direction);
    prefix->reserved = 0U;
    for (std::size_t i = kFrameHeaderSize + length; i < capacity; ++i) { bytes[i] = 0U; }
    return kStatusOk;
}

inline std::int32_t FrameUnseal(const Key &key, const void *frame, const std::size_t used,
                                void *plain, const std::size_t length, const std::uint64_t tag,
                                const std::uint64_t round, const Direction direction)
{
    if (!frame_detail::ArgumentsAreSane(plain, length, frame, used, tag, round, direction)) {
        return kStatusBadArgs;
    }
    const auto *prefix = static_cast<const FramePrefix *>(frame);
    if (prefix->tag != tag || prefix->round != round || prefix->magic != kFrameMagic ||
        prefix->version != kFrameVersion || prefix->direction != static_cast<std::uint8_t>(direction) ||
        prefix->reserved != 0U) {
        return kStatusBadSlot;
    }
    const auto *bytes = static_cast<const std::uint8_t *>(frame);
    for (std::size_t i = kFrameHeaderSize + length; i < used; ++i) {
        if (bytes[i] != 0U) { return kStatusBadSlot; }
    }
    return SecureUnseal(key, bytes + kFramePrefixSize, SecureSlotSize(length), plain, length);
}
} // namespace large
} // namespace secure_dma
#endif
