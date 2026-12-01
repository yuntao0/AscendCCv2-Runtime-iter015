// Copyright (c) 2026 Huawei Technologies Co., Ltd.
// Licensed under CANN Open Software License Agreement Version 2.0.
#include "memory/secure_dma/secure_dma_transfer.h"
#include <algorithm>
#include <cstdlib>
#include "memory/secure_dma/secure_dma_log.h"
namespace secure_dma {
namespace {
bool ReadLimit(const char* name, std::uint64_t& bytes)
{
    const char* raw = std::getenv(name);
    if (raw == nullptr) {
        bytes = kDefaultSmallCopyBytes;
        return true;
    }
    std::uint64_t parsed = 0;
    for (const char* digit = raw; *digit != '\0'; ++digit) {
        if (*digit < '0' || *digit > '9' || parsed > (kSyncCopySliceBytes - std::uint64_t(*digit - '0')) / 10U) {
            LogFailure(0, name, kStatusBadArgs, "small-copy limit must be decimal bytes in 1..268435456");
            return false;
        }
        parsed = parsed * 10U + std::uint64_t(*digit - '0');
    }
    if (parsed == 0) {
        LogFailure(0, name, kStatusBadArgs, "small-copy limit must be positive");
        return false;
    }
    bytes = parsed;
    return true;
}
} // namespace
bool CalculateSmallCopyGeometry(
    std::uint64_t threshold, std::uint64_t nativeMaximum, CopyMode mode, CopyGeometry& geometry)
{
    geometry = {};
    if (threshold == 0U || threshold > kSyncCopySliceBytes || nativeMaximum > kSyncCopySliceBytes ||
        (mode != CopyMode::kEager && mode != CopyMode::kCapture)) {
        return false;
    }
    const std::uint64_t overhead = mode == CopyMode::kEager ? kSlotHeaderSize : 64U;
    if (nativeMaximum <= overhead || (mode == CopyMode::kCapture && nativeMaximum % 64U != 0U)) {
        return false;
    }
    geometry.effectiveLimit = std::min(threshold, nativeMaximum - overhead);
    geometry.plainSlice = geometry.effectiveLimit;
    const auto wire = geometry.plainSlice + overhead;
    geometry.wireFrame = mode == CopyMode::kEager ? wire : (wire + 63U) & ~UINT64_C(63);
    return geometry.wireFrame <= nativeMaximum;
}
bool CalculateLargeCopyGeometry(std::uint64_t threshold, std::uint64_t nativeMaximum, CopyGeometry& geometry)
{
    // Large retains the 014 aligned frame and one slicing layer.
    if (!CalculateSmallCopyGeometry(threshold, nativeMaximum, CopyMode::kCapture, geometry)) {
        return false;
    }
    if (geometry.plainSlice >= 64U) {
        geometry.plainSlice -= geometry.plainSlice % 64U;
    }
    geometry.wireFrame = (geometry.plainSlice + 64U + 63U) & ~UINT64_C(63);
    return geometry.wireFrame <= nativeMaximum;
}
bool ReadSmallCopyLimits(SmallCopyLimits& limits)
{
    if (std::getenv("ASCEND_SECURE_MEMCPY_MAX_BYTES") != nullptr) {
        LogFailure(
            0, "packet-limit", kStatusBadArgs,
            "ASCEND_SECURE_MEMCPY_MAX_BYTES was removed; use ASCEND_SECURE_MEMCPY_SYNC_MAX_BYTES and "
            "ASCEND_SECURE_MEMCPY_ASYNC_MAX_BYTES");
        return false;
    }
    return ReadLimit("ASCEND_SECURE_MEMCPY_SYNC_MAX_BYTES", limits.synchronous) &&
           ReadLimit("ASCEND_SECURE_MEMCPY_ASYNC_MAX_BYTES", limits.asynchronous);
}
} // namespace secure_dma
