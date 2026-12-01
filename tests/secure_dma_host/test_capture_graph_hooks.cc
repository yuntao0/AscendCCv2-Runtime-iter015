#include <atomic>
#include <cassert>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <new>
#include <string>
#include <thread>
#include <vector>

#include "memory/secure_dma/secure_dma_capture_resource.h"

using rtError_t = int;
constexpr rtError_t RT_ERROR_NONE = 0;
constexpr rtError_t RT_ERROR_SECURE_MEMCPY_UNAVAILABLE = 1;
constexpr rtError_t RT_ERROR_MODEL_CAPTURED = 2;
constexpr rtError_t RT_ERROR_MODEL_EXE_FAILED = 3;
constexpr rtError_t RT_ERROR_INVALID_VALUE = 4;
constexpr rtError_t RT_ERROR_MEMORY_ALLOCATION = 5;
constexpr rtError_t RT_ERROR_STREAM_SYNC_TIMEOUT = 6;
constexpr uint8_t RT_MODEL_CAPTURE_EXECUTE_DEFAULT = 0;
constexpr uint8_t RT_MODEL_CAPTURE_EXECUTE_ASYNC = 1;
#define RT_LOG(...) ((void)0)
#define RT_LOG_OUTER_MSG_IMPL(...) ((void)0)
#define COND_RETURN_ERROR_MSG_INNER(test, code, ...) \
    do {                                             \
        if (test)                                    \
            return code;                             \
    } while (false)
enum class ErrorCode { EE1017 };
inline std::string RtFmtMsg(const char*, ...) { return {}; }
inline std::string CaptureModelStatusToString(int) { return {}; }

class ScopeGuard {
public:
    explicit ScopeGuard(std::function<void()> fn) : fn_(fn) {}
    ~ScopeGuard()
    {
        if (active_)
            fn_();
    }
    void ReleaseGuard() { active_ = false; }

private:
    std::function<void()> fn_;
    bool active_ = true;
};

namespace cce {
namespace runtime {
class Stream {
public:
    int Id_() const { return 7; }
};
} // namespace runtime
} // namespace cce
using Stream = cce::runtime::Stream;

namespace secure_dma {
struct HostWaitBudget {
    explicit HostWaitBudget(int32_t) {}
    int32_t Remaining() const { return 100; }
};
struct HostCompletion {
    static bool producer;
    static int waits;
    static bool HasHostProducer(Stream*) { return producer; }
    static rtError_t WaitStream(Stream*, int32_t)
    {
        ++waits;
        return RT_ERROR_NONE;
    }
};
bool HostCompletion::producer = false;
int HostCompletion::waits = 0;
} // namespace secure_dma

struct Model {
    int syncCalls = 0;
    int asyncCalls = 0;
    rtError_t launchResult = RT_ERROR_NONE;
    std::function<void()> onSyncExecute;
    std::function<void()> onAsyncExecute;
    virtual ~Model() = default;
    rtError_t Execute(Stream*, int32_t)
    {
        ++syncCalls;
        if (onSyncExecute)
            onSyncExecute();
        return launchResult;
    }
    rtError_t ExecuteAsync(Stream*)
    {
        ++asyncCalls;
        if (onAsyncExecute)
            onAsyncExecute();
        return launchResult;
    }
};
struct CondHandle {
    std::vector<Model*> children;
    std::vector<Model*> GetSubCaptureModels() { return children; }
};

struct CaptureModel : Model {
    std::vector<std::shared_ptr<secure_dma::CaptureResource>> secureDmaResources_;
    std::mutex secureDmaResourceMutex_, secureDmaReplayMutex_, sqBindMutex_;
    std::atomic<bool> hasSecureDmaResources_{false}, secureDmaExecutionFailed_{false};
    bool hostDrivenCaptureShapeUnsupported_ = false, secureDmaResourcesReleased_ = false;
    std::vector<Stream*> streams{&internalStream};
    Stream internalStream;
    std::vector<CondHandle*> condHandles_;
    std::vector<int> condHandleTaskMap_;
    int captureModelStatus_ = 1;
    uint32_t refCount_ = 0;
    int releasedJetty = 0, beforeCalls = 0, afterCalls = 0, buildCalls = 0;
    rtError_t beforeResult = RT_ERROR_NONE, afterResult = RT_ERROR_NONE, buildResult = RT_ERROR_NONE;
    bool capturing = false;
    uint32_t Id_() const { return 1; }
    bool IsCapturing() const { return capturing; }
    const std::vector<Stream*>& StreamList_() const { return streams; }
    rtError_t SetNotifyBeforeExecute(Stream*, CaptureModel*)
    {
        ++beforeCalls;
        return beforeResult;
    }
    rtError_t SetNotifyAfterExecute(Stream*, CaptureModel*)
    {
        ++afterCalls;
        return afterResult;
    }
    rtError_t BuildSqCq(Stream*)
    {
        ++buildCalls;
        if (buildResult == RT_ERROR_NONE)
            ++refCount_;
        return buildResult;
    }
    rtError_t InitAllSubCaptureModelCondTaskByDefValue() { return RT_ERROR_NONE; }
    void ReportCacheTrackData() {}
    void ReleaseAllJetty() { ++releasedJetty; }
    bool RejectHostDrivenCaptureShape()
    {
        hostDrivenCaptureShapeUnsupported_ = true;
        return HasHostDrivenSecureDmaResources();
    }
    bool HasHostDrivenSecureDmaResources() const;
    bool HasExclusiveSecureDmaResources() const;
    bool RequiresSecureDmaDeviceCompletion() const;
    rtError_t AddSecureDmaResource(const std::shared_ptr<secure_dma::CaptureResource>&);
    rtError_t ExecuteCommon(Stream*, int32_t, uint8_t);
    void ReleaseSecureDmaResources(bool);
    void CaptureModelExecuteFinish(uint32_t);
};
namespace RtCaptureModelStatus {
constexpr int READY = 1;
}

#include "capture_graph_hooks.generated.inc"

struct Resource : secure_dma::CaptureResource {
    explicit Resource(bool host, bool whole = false, bool exclusive = false)
        : host_(host), whole_(whole), exclusive_(exclusive)
    {}
    bool host_, whole_, exclusive_, ready = true, activateResult = true, completion = true;
    int activations = 0, cancellations = 0, releases = 0;
    bool releasedStopped = false;
    bool RequiresHostActivation() const override { return host_ || whole_; }
    bool RequiresExclusiveReplay() const override { return exclusive_; }
    bool CanActivate() const override { return ready; }
    bool Activate(Stream*) override
    {
        ++activations;
        return activateResult;
    }
    void CancelReplay() override { ++cancellations; }
    bool RequiresDeviceCompletion() const override { return completion; }
    void ReleaseCapture(bool stopped) override
    {
        ++releases;
        releasedStopped = stopped;
    }
};

int main()
{
    Stream stream;
    auto large = std::make_shared<Resource>(true);
    auto small = std::make_shared<Resource>(false, true);
    auto plain = std::make_shared<Resource>(false);
    assert(large->RequiresHostActivation());
    assert(small->RequiresHostActivation());
    assert(!plain->RequiresHostActivation());
    struct DefaultSmallGraph : secure_dma::CaptureResource {
        bool RequiresHostActivation() const override { return true; }
    };
    assert(DefaultSmallGraph().RequiresHostActivation());
    {
        CaptureModel model;
        assert(model.AddSecureDmaResource(large) == RT_ERROR_NONE);
        assert(model.HasHostDrivenSecureDmaResources());
        model.onSyncExecute = [&]() { assert(large->activations == 1); };
        assert(model.ExecuteCommon(&stream, -1, RT_MODEL_CAPTURE_EXECUTE_DEFAULT) == RT_ERROR_NONE);
        assert(large->activations == 1 && model.syncCalls == 1 && secure_dma::HostCompletion::waits == 1);
        model.ReleaseSecureDmaResources(true);
        model.ReleaseSecureDmaResources(false);
        assert(large->releases == 1 && large->releasedStopped);
    }
    {
        CaptureModel model;
        auto l = std::make_shared<Resource>(true);
        auto s = std::make_shared<Resource>(false, true);
        auto other = std::make_shared<Resource>(false);
        model.AddSecureDmaResource(l);
        model.AddSecureDmaResource(s);
        model.AddSecureDmaResource(other);
        assert(model.ExecuteCommon(&stream, -1, RT_MODEL_CAPTURE_EXECUTE_ASYNC) == RT_ERROR_NONE);
        assert(l->activations == 1 && s->activations == 1 && model.asyncCalls == 1);
        assert(other->activations == 0);
    }
    {
        CaptureModel model;
        auto l = std::make_shared<Resource>(true);
        l->ready = false;
        model.AddSecureDmaResource(l);
        assert(model.ExecuteCommon(&stream, -1, RT_MODEL_CAPTURE_EXECUTE_ASYNC) == RT_ERROR_SECURE_MEMCPY_UNAVAILABLE);
        assert(model.beforeCalls == 0 && model.asyncCalls == 0 && l->activations == 0);
    }
    for (int failure = 0; failure < 3; ++failure) {
        CaptureModel model;
        auto first = std::make_shared<Resource>(true);
        auto second = std::make_shared<Resource>(true);
        model.AddSecureDmaResource(first);
        model.AddSecureDmaResource(second);
        if (failure == 0)
            second->activateResult = false;
        if (failure == 1)
            model.launchResult = RT_ERROR_MODEL_EXE_FAILED;
        if (failure == 2)
            model.afterResult = RT_ERROR_MODEL_EXE_FAILED;
        assert(model.ExecuteCommon(&stream, -1, RT_MODEL_CAPTURE_EXECUTE_ASYNC) != RT_ERROR_NONE);
        assert(first->activations == 1 && first->cancellations == 1);
        assert(model.secureDmaExecutionFailed_.load());
        if (failure == 0)
            assert(model.asyncCalls == 0);
        if (failure != 0)
            assert(second->cancellations == 1);
        assert(model.ExecuteCommon(&stream, -1, RT_MODEL_CAPTURE_EXECUTE_ASYNC) == RT_ERROR_SECURE_MEMCPY_UNAVAILABLE);
    }
    for (int shape = 0; shape < 4; ++shape) {
        CaptureModel model;
        auto l = std::make_shared<Resource>(true);
        model.AddSecureDmaResource(l);
        if (shape == 0)
            model.streams.push_back(&stream);
        if (shape == 1)
            model.condHandleTaskMap_.push_back(1);
        if (shape == 2)
            model.hostDrivenCaptureShapeUnsupported_ = true;
        if (shape == 3)
            secure_dma::HostCompletion::producer = true;
        assert(model.ExecuteCommon(&stream, -1, RT_MODEL_CAPTURE_EXECUTE_ASYNC) == RT_ERROR_SECURE_MEMCPY_UNAVAILABLE);
        assert(model.asyncCalls == 0 && l->activations == 0);
        secure_dma::HostCompletion::producer = false;
    }
    {
        CaptureModel model;
        model.hostDrivenCaptureShapeUnsupported_ = true;
        assert(model.AddSecureDmaResource(std::make_shared<Resource>(true)) == RT_ERROR_SECURE_MEMCPY_UNAVAILABLE);
        assert(model.AddSecureDmaResource(plain) == RT_ERROR_NONE);
    }
    {
        CaptureModel model, child;
        CondHandle handle;
        handle.children.push_back(&child);
        model.condHandles_.push_back(&handle);
        child.AddSecureDmaResource(std::make_shared<Resource>(true));
        assert(model.HasHostDrivenSecureDmaResources());
        assert(model.RequiresSecureDmaDeviceCompletion());
        model.CaptureModelExecuteFinish(RT_ERROR_MODEL_EXE_FAILED);
        assert(model.secureDmaExecutionFailed_.load() && model.releasedJetty == 1);
        assert(model.ExecuteCommon(&stream, -1, RT_MODEL_CAPTURE_EXECUTE_ASYNC) == RT_ERROR_SECURE_MEMCPY_UNAVAILABLE);
    }
    {
        CaptureModel model;
        auto l = std::make_shared<Resource>(true, false, true);
        model.AddSecureDmaResource(l);
        assert(model.HasExclusiveSecureDmaResources());
        assert(model.ExecuteCommon(&stream, -1, RT_MODEL_CAPTURE_EXECUTE_ASYNC) == RT_ERROR_NONE);
        assert(model.refCount_ == 1 && l->activations == 1);
        // The copy node has become idle, but a later graph kernel is still running.
        l->ready = true;
        assert(model.ExecuteCommon(&stream, -1, RT_MODEL_CAPTURE_EXECUTE_ASYNC) == RT_ERROR_SECURE_MEMCPY_UNAVAILABLE);
        assert(model.beforeCalls == 1 && model.buildCalls == 1 && model.asyncCalls == 1);
        assert(l->activations == 1 && l->cancellations == 0);
        assert(!model.secureDmaExecutionFailed_.load());
        model.CaptureModelExecuteFinish(RT_ERROR_NONE);
        assert(model.refCount_ == 0);
        assert(model.ExecuteCommon(&stream, -1, RT_MODEL_CAPTURE_EXECUTE_ASYNC) == RT_ERROR_NONE);
        assert(l->activations == 2 && model.asyncCalls == 2);
    }
    {
        CaptureModel model;
        auto s = std::make_shared<Resource>(false, true);
        model.AddSecureDmaResource(s);
        assert(!model.HasExclusiveSecureDmaResources());
        assert(model.ExecuteCommon(&stream, -1, RT_MODEL_CAPTURE_EXECUTE_ASYNC) == RT_ERROR_NONE);
        assert(model.ExecuteCommon(&stream, -1, RT_MODEL_CAPTURE_EXECUTE_ASYNC) == RT_ERROR_NONE);
        assert(s->activations == 2 && model.asyncCalls == 2);
    }
    {
        CaptureModel model;
        model.AddSecureDmaResource(std::make_shared<Resource>(true, false, true));
        std::mutex gateMutex;
        std::condition_variable gate;
        bool entered = false, release = false;
        model.onAsyncExecute = [&]() {
            std::unique_lock<std::mutex> lock(gateMutex);
            entered = true;
            gate.notify_all();
            gate.wait(lock, [&]() { return release; });
        };
        rtError_t first = RT_ERROR_MODEL_EXE_FAILED, second = RT_ERROR_MODEL_EXE_FAILED;
        std::thread firstThread([&]() { first = model.ExecuteCommon(&stream, -1, RT_MODEL_CAPTURE_EXECUTE_ASYNC); });
        {
            std::unique_lock<std::mutex> lock(gateMutex);
            gate.wait(lock, [&]() { return entered; });
        }
        std::thread secondThread([&]() { second = model.ExecuteCommon(&stream, -1, RT_MODEL_CAPTURE_EXECUTE_ASYNC); });
        {
            std::lock_guard<std::mutex> lock(gateMutex);
            release = true;
        }
        gate.notify_all();
        firstThread.join();
        secondThread.join();
        assert(first == RT_ERROR_NONE && second == RT_ERROR_SECURE_MEMCPY_UNAVAILABLE);
        assert(model.asyncCalls == 1 && !model.secureDmaExecutionFailed_.load());
    }
}
