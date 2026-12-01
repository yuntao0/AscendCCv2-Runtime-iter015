// Copyright (c) 2026 Huawei Technologies Co., Ltd.
// Licensed under CANN Open Software License Agreement Version 2.0.
#ifndef CCE_RUNTIME_SECURE_DMA_PROTOCOL_H
#define CCE_RUNTIME_SECURE_DMA_PROTOCOL_H
#include <cstddef>
#include <cstdint>
// Mirrored byte-for-byte into AICPU. Each execution family defines its own descriptor.
namespace secure_dma {
enum class Direction : std::uint32_t { kH2D = 0U, kD2H = 1U };
constexpr std::uint32_t kSlotMagic = 0x43545231U;
constexpr std::uint32_t kNonceBytes = 12U;
struct SlotHeader {
    std::uint32_t magic;
    std::uint32_t cipherLength;
    std::uint8_t nonce[kNonceBytes];
    std::uint32_t reserved[5];
};
constexpr std::uint32_t kSlotHeaderSize = 40U;
static_assert(sizeof(SlotHeader) == kSlotHeaderSize, "slot header layout drifted");
constexpr std::int32_t kStatusOk = 0;
constexpr std::int32_t kStatusBase = 19100;
enum : std::int32_t {
    kStatusBadLayoutMagic = kStatusBase + 1,
    kStatusBadArgs = kStatusBase + 2,
    kStatusCryptoFailed = kStatusBase + 6,
    kStatusBadSlot = kStatusBase + 7,
    kStatusNoKey = kStatusBase + 8,
    kStatusInternal = kStatusBase + 10,
};
}
#endif
