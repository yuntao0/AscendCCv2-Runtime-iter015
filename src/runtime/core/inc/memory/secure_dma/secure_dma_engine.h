// Copyright (c) 2026 Huawei Technologies Co., Ltd.
// Licensed under CANN Open Software License Agreement Version 2.0.
#ifndef CCE_RUNTIME_SECURE_DMA_ENGINE_H
#define CCE_RUNTIME_SECURE_DMA_ENGINE_H
#include <cstdint>
#include <memory>
#include "runtime/base.h"
#include "memory/secure_dma/secure_dma_runtime.h"
namespace cce {
namespace runtime {
class Api;
class CaptureModel;
class Device;
class Stream;
} // namespace runtime
} // namespace cce
namespace secure_dma {
class DeviceServices;
class SmallGraphQueue;
class EagerSmallQueue;
class LargeCopyQueue;
struct CopyLogContext;
// Every secure entry converges here. Size dispatch precedes any per-copy allocation or submission.
class Engine {
public:
    static std::shared_ptr<Engine> Create(cce::runtime::Api& api, cce::runtime::Device& device);
    ~Engine();
    Engine(const Engine&) = delete;
    Engine& operator=(const Engine&) = delete;
    rtError_t CopyAsync(
        void* dst, const void* src, std::uint64_t length, Direction direction, cce::runtime::Stream* stream,
        std::uint64_t nativeMaximum = 0);
    rtError_t CopySync(
        void* dst, const void* src, std::uint64_t length, Direction direction, cce::runtime::Stream* stream);
    rtError_t PrepareCaptured(
        void* dst, const void* src, std::uint64_t length, Direction direction, cce::runtime::Stream* stream,
        cce::runtime::CaptureModel* model, std::uint64_t nativeMaximum = 0);
    // Check the original request against its effective single-frame plaintext limit.
    // A zero native maximum resolves the current sync or Host-to-Device async ceiling.
    rtError_t CheckSize(
        std::uint64_t length, bool synchronous, std::uint64_t nativeMaximum = 0,
        CopyMode mode = CopyMode::kEager) const;
    void Shutdown();

private:
    Engine(cce::runtime::Api& api, cce::runtime::Device& device);
    rtError_t Copy(
        void* dst, const void* src, std::uint64_t length, Direction direction, cce::runtime::Stream* stream,
        cce::runtime::CaptureModel* model, bool synchronous, std::uint64_t nativeMaximum);
    rtError_t CopyLarge(
        const TransferPlan& plan, cce::runtime::Stream* stream, cce::runtime::CaptureModel* model, bool synchronous,
        const CopyLogContext& log);
    cce::runtime::Device& device_;
    Dispatch dispatch_;
    SmallCopyLimits limits_;
    std::shared_ptr<DeviceServices> services_;
    std::mutex submissionMutex_; // Must outlive all queues borrowing it.
    std::shared_ptr<EagerSmallQueue> eagerSmall_;
    std::shared_ptr<SmallGraphQueue> smallGraph_;
    // Large-only state. No data buffers or per-stream cache are created while arming the small path.
    Key largeKey_{};
    std::mutex largeMutex_;
    std::shared_ptr<LargeCopyQueue> largeCopy_;
    bool largeClosed_ = false;
};
} // namespace secure_dma
#endif
