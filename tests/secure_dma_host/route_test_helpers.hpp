#pragma once
#include "api.hpp"
#include "memory/secure_dma/secure_dma_route.h"
#include <cstdlib>
inline void SetCopyLimits(const char* value)
{
    setenv("ASCEND_SECURE_MEMCPY_SYNC_MAX_BYTES", value, 1);
    setenv("ASCEND_SECURE_MEMCPY_ASYNC_MAX_BYTES", value, 1);
}
// Route tests use bounded payloads; copy_slicing separately compiles the production native loops.
inline bool TestCopyAsync(
    cce::runtime::Context* context, cce::runtime::Stream* stream, void* dst, const void* src, std::uint64_t count,
    rtMemcpyKind_t kind, rtError_t& result, std::uint64_t nativeMaximum = 0)
{
    secure_dma::AsyncCopyRoute route;
    if (!route.Prepare(context, stream, dst, src, count, kind, result)) {
        return false;
    }
    if (result == RT_ERROR_NONE) {
        const auto maximum = nativeMaximum != 0U ? nativeMaximum : cce::runtime::CalculateMemcpyAsyncSingleMaxSize(kind);
        if (!route.TryLargeCopy(maximum, result)) {
            result = route.Submit(dst, src, count);
        }
    }
    return true;
}
inline bool TestCopy2dAsync(
    cce::runtime::Context* context, cce::runtime::Stream* stream, void* dst, std::uint64_t dp, const void* src,
    std::uint64_t sp, std::uint64_t width, std::uint64_t height, rtMemcpyKind_t kind, rtError_t& result)
{
    if (!secure_dma::TryPrepare2dAsync(context, dst, dp, src, sp, width, height, kind, result)) {
        return false;
    }
    if (result == RT_ERROR_NONE && width && height) {
        return TestCopyAsync(context, stream, dst, src, width * height, kind, result);
    }
    return true;
}
