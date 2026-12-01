// Copyright (c) 2026 Huawei Technologies Co., Ltd.
// Licensed under CANN Open Software License Agreement Version 2.0.
#include "memory/secure_dma/secure_dma_engine.h"
#include "memory/secure_dma/secure_dma_small_graph.h"
#include "memory/secure_dma/secure_dma_small_eager.h"
#include "memory/secure_dma/secure_dma_large_copy.h"
#include "memory/secure_dma/secure_dma_executor.h"
#include "device.hpp"
#include "context.hpp"
#include "drv/driver.hpp"
#include "model/capture_model.hpp"
#include "stream.hpp"
#include "api.hpp"
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <map>
#include <unistd.h>
namespace secure_dma {
class DeviceServices {
public:
    ProgressExecutor executor;
    ProgressExecutor transportExecutor;
    size_t computeWorkers = 2U;
    ~DeviceServices()
    {
        // Keep both executors alive while their final jobs drain cross-executor wakeups.
        executor.Shutdown();
        transportExecutor.Shutdown();
    }
    static std::shared_ptr<DeviceServices> Acquire(cce::runtime::Device& device)
    {
        static std::mutex mutex;
        static std::map<cce::runtime::Device*, std::weak_ptr<DeviceServices>> devices;
        const std::lock_guard<std::mutex> guard(mutex);
        for (auto it = devices.begin(); it != devices.end();) {
            if (it->second.expired()) {
                it = devices.erase(it);
            } else {
                ++it;
            }
        }
        auto existing = devices.find(&device);
        if (existing != devices.end()) {
            if (auto service = existing->second.lock()) {
                return service;
            }
        }
        auto service = std::make_shared<DeviceServices>();
        if (!ReadWorkerCount(service->computeWorkers)) {
            return nullptr;
        }
        if (!service->executor.Start(service->computeWorkers) || !service->transportExecutor.Start(1U)) {
            LogFailure(0, "device-workers", kStatusInternal, "cannot start compute and transport workers");
            return nullptr;
        }
        devices[&device] = service;
        if (LogEnabled(LogLevel::kInfo)) {
            (void)std::fprintf(
                stderr,
                "[SECDMA] WORKERS pid=%ld device=%u scope=device compute_workers=%zu "
                "transport_workers=1 total_workers=%zu\n",
                static_cast<long>(getpid()), device.Id_(), service->computeWorkers, service->computeWorkers + 1U);
            (void)std::fflush(stderr);
        }
        return service;
    }

private:
    static bool ReadWorkerCount(size_t& workers)
    {
        const char* raw = std::getenv("ASCEND_SECURE_DMA_WORKERS");
        if (!raw) {
            workers = 2U;
            return true;
        }
        size_t count = 0U;
        constexpr size_t maximum = std::numeric_limits<size_t>::max() - 1U;
        for (const char* digit = raw; *digit != '\0'; ++digit) {
            if (*digit < '0' || *digit > '9' || count > (maximum - size_t(*digit - '0')) / 10U) {
                LogFailure(0, "ASCEND_SECURE_DMA_WORKERS", kStatusBadArgs, "expected a positive decimal worker count");
                return false;
            }
            count = count * 10U + size_t(*digit - '0');
        }
        if (count == 0U) {
            LogFailure(0, "ASCEND_SECURE_DMA_WORKERS", kStatusBadArgs, "worker count must be positive");
            return false;
        }
        workers = count;
        return true;
    }
};

Engine::Engine(cce::runtime::Api& api, cce::runtime::Device& device) : device_(device), dispatch_(api) {}
Engine::~Engine()
{
    Shutdown();
    volatile auto* bytes = reinterpret_cast<volatile std::uint8_t*>(&largeKey_);
    for (std::size_t i = 0; i < sizeof(largeKey_); ++i) {
        bytes[i] = 0;
    }
}
std::shared_ptr<Engine> Engine::Create(cce::runtime::Api& api, cce::runtime::Device& device)
{
    Key key{};
    struct WipeKey {
        Key& key;
        ~WipeKey()
        {
            volatile auto* bytes = reinterpret_cast<volatile std::uint8_t*>(&key);
            for (std::size_t i = 0; i < sizeof(key); ++i) {
                bytes[i] = 0;
            }
        }
    } wipe{key};
    try {
        auto engine = std::shared_ptr<Engine>(new Engine(api, device));
        if (!ReadSmallCopyLimits(engine->limits_) || !LoadKeyFromEnvironment(key) ||
            engine->dispatch_.Arm() != kStatusOk) {
            return nullptr;
        }
        engine->services_ = DeviceServices::Acquire(device);
        if (!engine->services_) {
            return nullptr;
        }
        engine->smallGraph_ = std::make_shared<SmallGraphQueue>(
            device.Driver_(), device.Id_(), key, engine->dispatch_, engine->services_->executor,
            engine->submissionMutex_);
        engine->eagerSmall_ = std::make_shared<EagerSmallQueue>(
            device.Driver_(), device.Id_(), key, engine->dispatch_, engine->services_->executor,
            engine->submissionMutex_);
        engine->largeKey_ = key;
        return engine;
    } catch (...) {
        return nullptr;
    }
}
rtError_t Engine::CheckSize(std::uint64_t length, bool synchronous, std::uint64_t nativeMaximum, CopyMode mode) const
{
    if (length == 0) {
        return RT_ERROR_INVALID_VALUE;
    }
    if (nativeMaximum == 0U) {
        nativeMaximum = synchronous ? kSyncCopySliceBytes :
                                      cce::runtime::CalculateMemcpyAsyncSingleMaxSize(RT_MEMCPY_HOST_TO_DEVICE);
    }
    CopyGeometry geometry;
    if (!CalculateSmallCopyGeometry(
            synchronous ? limits_.synchronous : limits_.asynchronous, nativeMaximum, mode, geometry)) {
        return RT_ERROR_INVALID_VALUE;
    }
    return length > geometry.effectiveLimit ? RT_ERROR_FEATURE_NOT_SUPPORT : RT_ERROR_NONE;
}
namespace {
CopyLogContext DiagnosticCopy(
    const TransferPlan& plan, cce::runtime::Device& device, cce::runtime::Stream* stream,
    cce::runtime::CaptureModel* model, bool synchronous, std::uint64_t serial, std::uint64_t threshold,
    std::uint64_t nativeMaximum, std::uint64_t limit, const CopyGeometry& geometry)
{
    CopyLogContext log;
    log.serial = serial;
    log.bytes = plan.totalLength;
    log.device = device.Id_();
    log.requestedThreshold = threshold;
    log.nativeLimit = nativeMaximum;
    log.limit = limit;
    log.plainSlice = geometry.plainSlice;
    log.wireFrame = geometry.wireFrame;
    log.direction = static_cast<std::uint32_t>(plan.direction);
    log.synchronous = synchronous;
    log.captured = model != nullptr;
    if (model) {
        log.model = model->Id_();
    }
    log.stream = stream->Id_();
    log.taskStream = stream->AllocTaskStreamId();
    log.streamFlags = stream->Flags();
    auto* context = stream->Context_();
    log.context = reinterpret_cast<std::uintptr_t>(context);
    if (context) {
        log.defaultStream = stream == context->DefaultStream_() ? 1 : 0;
    }
    return log;
}
} // namespace
rtError_t Engine::Copy(
    void* dst, const void* src, std::uint64_t length, Direction direction, cce::runtime::Stream* stream,
    cce::runtime::CaptureModel* model, bool synchronous, std::uint64_t nativeMaximum)
{
    const auto serial = NextSerial();
    const auto earlyFailure = [serial](rtError_t status, const char* reason) {
        LogFailure(serial, "route", status, reason);
        return status;
    };
    if (!dst || !src || !length || !stream || !device_.Driver_() ||
        (direction != Direction::kH2D && direction != Direction::kD2H)) {
        return earlyFailure(RT_ERROR_INVALID_VALUE, "invalid arguments");
    }
    const auto threshold = synchronous ? limits_.synchronous : limits_.asynchronous;
    if (nativeMaximum == 0U) {
        nativeMaximum = synchronous ?
                            kSyncCopySliceBytes :
                            cce::runtime::CalculateMemcpyAsyncSingleMaxSize(
                                direction == Direction::kH2D ? RT_MEMCPY_HOST_TO_DEVICE : RT_MEMCPY_DEVICE_TO_HOST);
    }
    // The chosen entry owns the mode. A live stream flag must never switch geometry.
    const auto mode = model ? CopyMode::kCapture : CopyMode::kEager;
    if (!model && stream->IsCapturing()) {
        return earlyFailure(RT_ERROR_FEATURE_NOT_SUPPORT, "eager entry requires a noncapturing stream");
    }
    CopyGeometry geometry;
    if (!CalculateSmallCopyGeometry(threshold, nativeMaximum, mode, geometry)) {
        return earlyFailure(RT_ERROR_INVALID_VALUE, "invalid wire geometry");
    }
    const auto limit = geometry.effectiveLimit;
    const TransferPlan plan{
        direction, reinterpret_cast<std::uint64_t>(src), reinterpret_cast<std::uint64_t>(dst), length};
    if (mode == CopyMode::kEager && length <= limit) {
        // This branch prepares only the six scalar identities needed by its one-shot job.
        // Graph/large metadata and their storage/queues are not involved in an eager request.
        const EagerSmallLogContext log{serial,        length,
                                       device_.Id_(), reinterpret_cast<std::uintptr_t>(stream->Context_()),
                                       stream->Id_(), synchronous};
        const auto route = [&](rtError_t status, const char* decision, const char* reason) {
            if (LogEnabled(status == RT_ERROR_NONE ? LogLevel::kInfo : LogLevel::kError)) {
                CopyGeometry whole;
                (void)CalculateSmallCopyGeometry(length, nativeMaximum, CopyMode::kEager, whole);
                LogCopy(
                    DiagnosticCopy(
                        plan, device_, stream, nullptr, synchronous, serial, threshold, nativeMaximum, limit, whole),
                    "ROUTE", "small-eager", decision, reason, status);
            }
            return status;
        };
        if (!dispatch_.SupportsSecureCopy(stream)) {
            return route(RT_ERROR_FEATURE_NOT_SUPPORT, "refuse", "unsupported-platform");
        }
        (void)route(RT_ERROR_NONE, "select", "within-limit");
        try {
            if (synchronous) {
                const auto prior = stream->Synchronize();
                if (prior != RT_ERROR_NONE) {
                    return route(prior, "refuse", "prior-stream-wait");
                }
            }
            const auto submitted = eagerSmall_->Copy(plan, stream, log);
            if (submitted != RT_ERROR_NONE) {
                return route(submitted, "refuse", "small-eager-submit");
            }
            if (!synchronous) {
                return submitted;
            }
            const auto completed = stream->Synchronize();
            return completed == RT_ERROR_NONE ? completed : route(completed, "refuse", "completion-wait");
        } catch (...) {
            return route(RT_ERROR_MEMORY_ALLOCATION, "refuse", "allocation-exception");
        }
    }
    // Only graph and large paths prepare their diagnostic/lifecycle metadata.
    if (length > limit) {
        if (!CalculateLargeCopyGeometry(threshold, nativeMaximum, geometry)) {
            return earlyFailure(RT_ERROR_INVALID_VALUE, "invalid large geometry");
        }
    } else {
        (void)CalculateSmallCopyGeometry(length, nativeMaximum, mode, geometry);
    }
    const auto log =
        DiagnosticCopy(plan, device_, stream, model, synchronous, serial, threshold, nativeMaximum, limit, geometry);
    const auto refuse = [&log](rtError_t status, const char* reason, const char* path) {
        LogCopy(log, "ROUTE", path, "refuse", reason, status);
        return status;
    };
    if (length > limit) {
        return CopyLarge(plan, stream, model, synchronous, log);
    }
    if (!dispatch_.SupportsSecureCopy(stream) || !model->IsSoftwareSqEnable()) {
        return refuse(RT_ERROR_FEATURE_NOT_SUPPORT, "unsupported-platform-or-graph", "small-graph");
    }
    LogCopy(log, "ROUTE", "small-graph", "select", "within-limit", RT_ERROR_NONE);
    try {
        const auto submitted = smallGraph_->Copy(plan, stream, model, log);
        return submitted == RT_ERROR_NONE ? submitted : refuse(submitted, "small-graph-submit", "small-graph");
    } catch (...) {
        return refuse(RT_ERROR_MEMORY_ALLOCATION, "allocation-exception", "small-graph");
    }
}
rtError_t Engine::CopyAsync(
    void* dst, const void* src, std::uint64_t length, Direction direction, cce::runtime::Stream* stream,
    std::uint64_t nativeMaximum)
{
    return Copy(dst, src, length, direction, stream, nullptr, false, nativeMaximum);
}
rtError_t Engine::CopyLarge(
    const TransferPlan& plan, cce::runtime::Stream* stream, cce::runtime::CaptureModel* model, bool synchronous,
    const CopyLogContext& log)
{
    const char* path = "large";
    const auto refuse = [&log, &path](rtError_t status, const char* reason) {
        LogCopy(log, "ROUTE", path, "refuse", reason, status);
        return status;
    };
    if (!dispatch_.SupportsSecureCopy(stream) || (model && !model->IsSoftwareSqEnable())) {
        return refuse(RT_ERROR_FEATURE_NOT_SUPPORT, "unsupported-platform-or-graph");
    }
    const auto sliceBytes = log.plainSlice;
    try {
        std::shared_ptr<LargeCopyQueue> queue;
        {
            const std::lock_guard<std::mutex> lock(largeMutex_);
            if (largeClosed_) {
                return refuse(RT_ERROR_SECURE_MEMCPY_UNAVAILABLE, "engine-closed");
            }
            if (!largeCopy_) {
                largeCopy_ = std::make_shared<LargeCopyQueue>(
                    device_.Driver_(), device_.Id_(), largeKey_, dispatch_, services_->executor,
                    services_->transportExecutor, services_->computeWorkers);
            }
            queue = largeCopy_;
        }
        if (synchronous) {
            const auto prior = stream->Synchronize();
            if (prior != RT_ERROR_NONE) {
                return refuse(prior, "prior-stream-wait");
            }
        }
        path = "large-pipeline";
        LogCopy(
            log, "ROUTE", path, "select", model ? "graph-node-owned-double-buffer" : "request-owned-double-buffer",
            RT_ERROR_NONE);
        rtError_t submitted;
        {
            // Keep HostTicket order consistent with native submissions across all three queues.
            const std::lock_guard<std::mutex> admission(submissionMutex_);
            submitted = queue->Copy(plan, stream, sliceBytes, log, model);
        }
        if (submitted != RT_ERROR_NONE) {
            return refuse(submitted, "large-copy-submit");
        }
        if (!synchronous) {
            return submitted;
        }
        const auto completed = stream->Synchronize();
        return completed == RT_ERROR_NONE ? completed : refuse(completed, "completion-wait");
    } catch (...) {
        return refuse(RT_ERROR_MEMORY_ALLOCATION, "allocation-exception");
    }
}
rtError_t Engine::CopySync(
    void* dst, const void* src, std::uint64_t length, Direction direction, cce::runtime::Stream* stream)
{
    if (!dst || !src || !length || length - 1U > UINTPTR_MAX - reinterpret_cast<std::uintptr_t>(dst) ||
        length - 1U > UINTPTR_MAX - reinterpret_cast<std::uintptr_t>(src)) {
        return RT_ERROR_INVALID_VALUE;
    }
    return Copy(dst, src, length, direction, stream, nullptr, true, kSyncCopySliceBytes);
}
rtError_t Engine::PrepareCaptured(
    void* dst, const void* src, std::uint64_t length, Direction direction, cce::runtime::Stream* stream,
    cce::runtime::CaptureModel* model, std::uint64_t nativeMaximum)
{
    if (!model) {
        return RT_ERROR_INVALID_VALUE;
    }
    return Copy(dst, src, length, direction, stream, model, false, nativeMaximum);
}
void Engine::Shutdown()
{
    std::shared_ptr<LargeCopyQueue> large;
    {
        const std::lock_guard<std::mutex> lock(largeMutex_);
        largeClosed_ = true;
        large = largeCopy_;
    }
    if (large) {
        large->Shutdown();
    }
    if (eagerSmall_) {
        eagerSmall_->Shutdown();
    }
    if (smallGraph_) {
        smallGraph_->Shutdown();
    }
}
} // namespace secure_dma
