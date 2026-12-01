// Copyright (c) 2026 Huawei Technologies Co., Ltd.
// Licensed under CANN Open Software License Agreement Version 2.0.
#ifndef CCE_RUNTIME_SECURE_DMA_TRANSFER_H
#define CCE_RUNTIME_SECURE_DMA_TRANSFER_H
#include <cstdint>
#include "memory/secure_dma/secure_dma_protocol.h"
namespace secure_dma {
// One original API request; the encrypted path owns its only slicing layer.
struct TransferPlan {
    Direction direction;
    std::uint64_t srcAddr;
    std::uint64_t dstAddr;
    std::uint64_t totalLength;
};
constexpr std::uint64_t kSyncCopySliceBytes = 256ULL << 20U;
constexpr std::uint64_t kDefaultSmallCopyBytes = 16ULL << 20U;
struct SmallCopyLimits {
    std::uint64_t synchronous = kDefaultSmallCopyBytes;
    std::uint64_t asynchronous = kDefaultSmallCopyBytes;
};
enum class CopyMode { kEager, kCapture };
struct CopyGeometry {
    std::uint64_t effectiveLimit = 0;
    std::uint64_t plainSlice = 0;
    std::uint64_t wireFrame = 0;
};
// Keep the requested threshold distinct from the native limit, which includes
// the frame header and padding. False means no valid aligned frame fits.
bool CalculateSmallCopyGeometry(
    std::uint64_t threshold, std::uint64_t nativeMaximum, CopyMode mode, CopyGeometry& geometry);
bool CalculateLargeCopyGeometry(std::uint64_t threshold, std::uint64_t nativeMaximum, CopyGeometry& geometry);
// Read once when the Context creates its Engine. Invalid configuration refuses secure copies.
bool ReadSmallCopyLimits(SmallCopyLimits& limits);
} // namespace secure_dma
#endif
