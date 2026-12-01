// Copyright (c) 2026 Huawei Technologies Co., Ltd.
// Licensed under CANN Open Software License Agreement Version 2.0.
#ifndef CCE_RUNTIME_SECURE_DMA_ROUTE_H
#define CCE_RUNTIME_SECURE_DMA_ROUTE_H
#include <cstddef>
#include <cstdint>
#include <memory>
#include "memory/secure_dma/secure_dma_transfer.h"
#include "runtime/base.h"
#include "runtime/rt_mem_queue.h"
namespace cce { namespace runtime { class Context; class Stream; } }
namespace secure_dma {
class Engine;
// True means handled (including refusal). Only switch-off and non-host/device directions may fall through.
// Resolve before native address rewriting and route the original request before native slicing.
class AsyncCopyRoute {
public:
    bool Prepare(
        cce::runtime::Context*, cce::runtime::Stream*, void* dst, const void* src, std::uint64_t cnt,
        rtMemcpyKind_t kind, rtError_t& result);
    rtError_t Submit(void* dst, const void* src, std::uint64_t count);
    // Select the secure large path from the original length and the actual native wire ceiling.
    bool TryLargeCopy(std::uint64_t nativeMaximum, rtError_t& result);

private:
    std::shared_ptr<Engine> engine_;
    std::uint64_t nativeMaximum_ = 0;
    cce::runtime::Context* context_ = nullptr;
    cce::runtime::Stream* stream_ = nullptr;
    Direction direction_ = Direction::kH2D;
    CopyMode mode_ = CopyMode::kEager;
    void* originalDst_ = nullptr;
    const void* originalSrc_ = nullptr;
    std::uint64_t originalBytes_ = 0;
};
bool TryRouteSync(cce::runtime::Context*, void* dst, const void* src,
                  std::uint64_t cnt, rtMemcpyKind_t kind, rtError_t& result);
// A handled, valid, non-empty contiguous 2D copy continues through the original-request 1D route.
bool TryPrepare2dAsync(
    cce::runtime::Context*, void* dst, std::uint64_t dstPitch, const void* src, std::uint64_t srcPitch,
    std::uint64_t width, std::uint64_t height, rtMemcpyKind_t kind, rtError_t& result);
bool TryRoute2dSync(cce::runtime::Context*, void* dst, std::uint64_t dstPitch,
                    const void* src, std::uint64_t srcPitch, std::uint64_t width, std::uint64_t height,
                    rtMemcpyKind_t kind, rtError_t& result);
// Resolve secure policy and preflight every member, before a batch starts submitting work.
bool TryPrepareBatch(
    cce::runtime::Context*, void* const* dsts, void* const* srcs, const std::size_t* sizes, std::size_t count,
    bool synchronous, std::size_t* failIdx, rtError_t& result);
}
#endif
