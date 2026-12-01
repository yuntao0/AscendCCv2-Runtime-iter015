// Copyright (c) 2026 Huawei Technologies Co., Ltd.
// Licensed under CANN Open Software License Agreement Version 2.0.
#include "memory/secure_dma/secure_dma_route.h"
#include "memory/secure_dma/secure_dma_engine.h"
#include "memory/secure_dma/secure_dma_log.h"
#include "model/capture_model.hpp"
#include "context.hpp"
#include "device.hpp"
#include "drv/driver.hpp"
#include "stream.hpp"
#include "uvm_callback.hpp"
#include "api.hpp"
#include <algorithm>
namespace secure_dma {
using cce::runtime::Context;
using cce::runtime::Stream;
using cce::runtime::CaptureModel;
namespace {
bool HostDeviceKind(rtMemcpyKind_t kind)
{
    return kind == RT_MEMCPY_HOST_TO_DEVICE || kind == RT_MEMCPY_DEVICE_TO_HOST ||
           kind == RT_MEMCPY_HOST_TO_DEVICE_EX || kind == RT_MEMCPY_DEVICE_TO_HOST_EX ||
           kind == RT_MEMCPY_DEFAULT || kind == RT_MEMCPY_MANAGED;
}
bool ResolveEngine(Context* context, std::shared_ptr<Engine>& engine, rtError_t& result)
{
    if (!context) { result = RT_ERROR_INVALID_VALUE; return true; }
    result = context->AcquireSecureDmaEngine(engine);
    return result != RT_ERROR_NONE || engine != nullptr;
}
// Synchronous DEFAULT reaches ApiImpl without direction normalization. Infer before size routing.
bool ResolveDirection(Context* context, const void* dst, const void* src, rtMemcpyKind_t kind,
                      Direction& direction, rtError_t& result)
{
    if (kind == RT_MEMCPY_MANAGED) { result = RT_ERROR_FEATURE_NOT_SUPPORT; return true; }
    if (kind == RT_MEMCPY_DEFAULT) {
        auto* device = context->Device_();
        auto* driver = device ? device->Driver_() : nullptr;
        if (!driver) { result = RT_ERROR_INVALID_VALUE; return true; }
        rtPtrAttributes_t source{}, destination{};
        result = driver->PtrGetAttributes(src, &source);
        if (result != RT_ERROR_NONE) { return true; }
        result = driver->PtrGetAttributes(dst, &destination);
        if (result != RT_ERROR_NONE) { return true; }
        const auto isHost = [](rtMemLocationType type) {
            return type == RT_MEMORY_LOC_HOST || type == RT_MEMORY_LOC_UNREGISTERED;
        };
        if (isHost(source.location.type) && destination.location.type == RT_MEMORY_LOC_DEVICE) {
            kind = RT_MEMCPY_HOST_TO_DEVICE;
        } else if (source.location.type == RT_MEMORY_LOC_DEVICE && isHost(destination.location.type)) {
            kind = RT_MEMCPY_DEVICE_TO_HOST;
        } else if ((isHost(source.location.type) && isHost(destination.location.type)) ||
                   (source.location.type == RT_MEMORY_LOC_DEVICE && destination.location.type == RT_MEMORY_LOC_DEVICE)) {
            return false;
        } else { result = RT_ERROR_FEATURE_NOT_SUPPORT; return true; }
    }
    direction = (kind == RT_MEMCPY_HOST_TO_DEVICE || kind == RT_MEMCPY_HOST_TO_DEVICE_EX)
        ? Direction::kH2D : Direction::kD2H;
    return true;
}
bool ResolveRequest(Context* context, void* dst, const void* src, rtMemcpyKind_t kind,
                    std::shared_ptr<Engine>& engine, Direction& direction, rtError_t& result)
{
    if (!HostDeviceKind(kind)) { return false; }
    if (!ResolveEngine(context, engine, result)) { return false; }
    if (!context || (result != RT_ERROR_NONE && kind != RT_MEMCPY_DEFAULT)) { return true; }
    // A confirmed same-side DEFAULT is outside this route even when secure arming failed.
    rtError_t directionResult = RT_ERROR_NONE;
    if (!ResolveDirection(context, dst, src, kind, direction, directionResult)) { return false; }
    if (result == RT_ERROR_NONE) { result = directionResult; }
    return true;
}
rtError_t SubmitCopy(
    const std::shared_ptr<Engine>& engine, Context* context, Stream* stream, void* dst, const void* src,
    std::uint64_t count, Direction direction, bool synchronous, std::uint64_t nativeMaximum = 0, CopyMode mode = CopyMode::kEager)
{
    if (!stream) { stream = context->DefaultStream_(); }
    if (!stream) { return RT_ERROR_INVALID_VALUE; }
    if (!synchronous && (stream->IsCapturing() ? CopyMode::kCapture : CopyMode::kEager) != mode) {
        LogFailure(0U, "route-mode", RT_ERROR_FEATURE_NOT_SUPPORT, "capture state changed after route preparation");
        return RT_ERROR_FEATURE_NOT_SUPPORT;
    }
    if (cce::runtime::UvmCallback::IsUvmMem(src, count) || cce::runtime::UvmCallback::IsUvmMem(dst, count)) {
        return RT_ERROR_FEATURE_NOT_SUPPORT;
    }
    if (synchronous) { return engine->CopySync(dst, src, count, direction, stream); }
    if (mode == CopyMode::kEager) { return engine->CopyAsync(dst, src, count, direction, stream, nativeMaximum); }
    Stream* owner = stream->GetCaptureStream() ? stream->GetCaptureStream() : stream;
    auto* model = dynamic_cast<CaptureModel*>(owner->Model_());
    if (!model) { return RT_ERROR_FEATURE_NOT_SUPPORT; }
    const rtError_t result = engine->PrepareCaptured(dst, src, count, direction, stream, model, nativeMaximum);
    if (result != RT_ERROR_NONE) { model->TerminateCapture(); }
    return result;
}
bool Route2d(
    Context* context, void* dst, std::uint64_t dstPitch, const void* src, std::uint64_t srcPitch, std::uint64_t width,
    std::uint64_t height, rtMemcpyKind_t kind, bool synchronous, rtError_t& result)
{
    std::shared_ptr<Engine> engine;
    Direction direction = Direction::kH2D;
    if (!ResolveRequest(context, dst, src, kind, engine, direction, result)) { return false; }
    if (result != RT_ERROR_NONE) { return true; }
    if (!width || !height) { result = RT_ERROR_NONE; return true; }
    if (height > UINT64_MAX / width) { result = RT_ERROR_INVALID_VALUE; return true; }
    if (srcPitch != width || dstPitch != width) { result = RT_ERROR_FEATURE_NOT_SUPPORT; return true; }
    if (synchronous) {
        result = SubmitCopy(engine, context, nullptr, dst, src, width * height, direction, true);
    }
    return true;
}
} // namespace
bool AsyncCopyRoute::Prepare(
    Context* context, Stream* stream, void* dst, const void* src, std::uint64_t count, rtMemcpyKind_t kind,
    rtError_t& result)
{
    if (!ResolveRequest(context, dst, src, kind, engine_, direction_, result)) {
        return false;
    }
    if (result != RT_ERROR_NONE) {
        return true;
    }
    context_ = context;
    stream_ = stream ? stream : context->DefaultStream_();
    if (!stream_ || !dst || !src || !count || count - 1U > UINTPTR_MAX - reinterpret_cast<std::uintptr_t>(dst) ||
        count - 1U > UINTPTR_MAX - reinterpret_cast<std::uintptr_t>(src)) {
        result = RT_ERROR_INVALID_VALUE;
    } else if (cce::runtime::UvmCallback::IsUvmMem(src, count) || cce::runtime::UvmCallback::IsUvmMem(dst, count)) {
        result = RT_ERROR_FEATURE_NOT_SUPPORT;
    }
    mode_ = stream_ && stream_->IsCapturing() ? CopyMode::kCapture : CopyMode::kEager;
    originalDst_ = dst;
    originalSrc_ = src;
    originalBytes_ = count;
    return true;
}
bool AsyncCopyRoute::TryLargeCopy(std::uint64_t nativeMaximum, rtError_t& result)
{
    nativeMaximum_ = nativeMaximum;
    if (!engine_) {
        return false;
    }
    const auto sizeResult = engine_->CheckSize(originalBytes_, false, nativeMaximum_, mode_);
    if (sizeResult == RT_ERROR_NONE) { return false; }
    if (sizeResult != RT_ERROR_FEATURE_NOT_SUPPORT) { result = sizeResult; return true; }
    result = SubmitCopy(
        engine_, context_, stream_, originalDst_, originalSrc_, originalBytes_, direction_, false, nativeMaximum_, mode_);
    return true;
}
rtError_t AsyncCopyRoute::Submit(void* dst, const void* src, std::uint64_t count)
{
    return SubmitCopy(engine_, context_, stream_, dst, src, count, direction_, false, nativeMaximum_, mode_);
}
bool TryRouteSync(Context* context, void* dst, const void* src, std::uint64_t count,
                  rtMemcpyKind_t kind, rtError_t& result)
{
    std::shared_ptr<Engine> engine;
    Direction direction = Direction::kH2D;
    if (!ResolveRequest(context, dst, src, kind, engine, direction, result)) {
        return false;
    }
    if (result == RT_ERROR_NONE) {
        result = SubmitCopy(engine, context, nullptr, dst, src, count, direction, true);
    }
    return true;
}
bool TryPrepare2dAsync(
    Context* context, void* dst, std::uint64_t dstPitch, const void* src, std::uint64_t srcPitch, std::uint64_t width,
    std::uint64_t height, rtMemcpyKind_t kind, rtError_t& result)
{
    return Route2d(context, dst, dstPitch, src, srcPitch, width, height, kind, false, result);
}
bool TryRoute2dSync(Context* context, void* dst, std::uint64_t dstPitch, const void* src,
                    std::uint64_t srcPitch, std::uint64_t width, std::uint64_t height,
                    rtMemcpyKind_t kind, rtError_t& result)
{
    return Route2d(context, dst, dstPitch, src, srcPitch, width, height, kind, true, result);
}
bool TryPrepareBatch(
    Context* context, void* const* dsts, void* const* srcs, const std::size_t* sizes, std::size_t count,
    bool synchronous, std::size_t* failIdx, rtError_t& result)
{
    std::shared_ptr<Engine> engine;
    if (!ResolveEngine(context, engine, result)) { return false; }
    if (result != RT_ERROR_NONE) { if (failIdx) { *failIdx = 0; } return true; }
    if ((!sizes || !dsts || !srcs) && count) {
        result = RT_ERROR_INVALID_VALUE;
        if (failIdx) {
            *failIdx = 0;
        }
        return true;
    }
    for (std::size_t i = 0; i < count; ++i) {
        bool syncCopy = synchronous;
        rtMemcpyKind_t kind = RT_MEMCPY_HOST_TO_DEVICE;
        if (!syncCopy) {
            auto* device = context->Device_();
            auto* driver = device ? device->Driver_() : nullptr;
            if (!driver) {
                result = RT_ERROR_INVALID_VALUE;
            } else {
                rtPtrAttributes_t source{}, destination{};
                result = driver->PtrGetAttributes(srcs[i], &source);
                if (result == RT_ERROR_NONE) {
                    result = driver->PtrGetAttributes(dsts[i], &destination);
                }
                // LoopMemcpyAsync delivers pageable members through MemCopySync.
                syncCopy = source.location.type == RT_MEMORY_LOC_UNREGISTERED ||
                           destination.location.type == RT_MEMORY_LOC_UNREGISTERED;
                kind = source.location.type == RT_MEMORY_LOC_DEVICE ? RT_MEMCPY_DEVICE_TO_HOST :
                                                                     RT_MEMCPY_HOST_TO_DEVICE;
            }
            if (result != RT_ERROR_NONE) {
                if (failIdx) {
                    *failIdx = i;
                }
                return true;
            }
        }
        const auto sliceBytes =
            syncCopy ? kSyncCopySliceBytes : cce::runtime::CalculateMemcpyAsyncSingleMaxSize(kind);
        result = engine->CheckSize(sizes[i], syncCopy, sliceBytes);
        // Eager large requests now have an encrypted implementation; zero/invalid lengths still fail.
        if (result == RT_ERROR_FEATURE_NOT_SUPPORT) { result = RT_ERROR_NONE; }
        if (result != RT_ERROR_NONE) { if (failIdx) { *failIdx = i; } return true; }
    }
    return true;
}
} // namespace secure_dma
