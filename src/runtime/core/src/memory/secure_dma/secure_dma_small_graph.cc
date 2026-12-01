// Copyright (c) 2026 Huawei Technologies Co., Ltd.
#include "memory/secure_dma/secure_dma_small_graph.h"
#include "memory/secure_dma/secure_dma_small_graph_protocol.h"
#include "memory/secure_dma/secure_dma_completion.h"
#include "memory/secure_dma/secure_dma_capture_resource.h"
#include "memory/secure_dma/secure_dma_log.h"
#include "memory/secure_dma/secure_dma_small_graph_storage.h"
#include "model/capture_model.hpp"
#include "drv/driver.hpp"
#include "stream.hpp"
#include <algorithm>
#include <utility>
namespace secure_dma {
using namespace small_graph;
class SmallGraphRequest final : public CaptureResource, public std::enable_shared_from_this<SmallGraphRequest> {
public:
    SmallGraphRequest(
        cce::runtime::Driver* driver, uint32_t deviceId, const Key& key, const TransferPlan& plan,
        ProgressExecutor& executor, const CopyLogContext& log)
        : key_(key),
          plan_(plan),
          executor_(executor),
          transport_(driver, log.serial),
          storage_(driver, deviceId, log.serial),
          log_(log)
    {}
    ~SmallGraphRequest() override
    {
        volatile auto* key = reinterpret_cast<volatile uint8_t*>(&key_);
        for (size_t i = 0; i < sizeof(key_); ++i) {
            key[i] = 0;
        }
        ReleaseBuffers();
    }
    bool Allocate()
    {
        if (!storage_.Allocate(plan_)) {
            return false;
        }
        address_ = storage_.Address();
        host_ = storage_.HostFrame();
        return true;
    }
    uint64_t Address() const { return address_; }
    bool RequiresDeviceCompletion() const override { return true; }
    bool RequiresHostActivation() const override { return true; }
    bool CanActivate() const override
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        return !cancelled_ && !busy_;
    }
    bool Activate(cce::runtime::Stream* stream) override
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        try {
            return ActivateLocked(stream);
        } catch (...) {
            cancelled_ = true;
            busy_ = false;
            if (ticket_) {
                ticket_->Finish(RT_ERROR_MEMORY_ALLOCATION);
            }
            LogCopy(
                log_, "RUN", "small-graph", "refuse", "activation-exception", RT_ERROR_MEMORY_ALLOCATION, address_,
                round_, stream ? stream->Id_() : -1);
            return false;
        }
    }
    bool ActivateLocked(cce::runtime::Stream* stream)
    {
        const auto replayStream = stream ? stream->Id_() : -1;
        if (cancelled_ || busy_ || round_ == UINT64_MAX) {
            LogCopy(
                log_, "RUN", "small-graph", "refuse", "busy-or-cancelled", RT_ERROR_SECURE_MEMCPY_UNAVAILABLE, address_,
                round_, replayStream);
            return false;
        }
        if (plan_.direction == Direction::kH2D && HostCompletion::HasHostProducer(stream)) {
            LogCopy(
                log_, "RUN", "small-graph", "refuse", "host-producer", RT_ERROR_SECURE_MEMCPY_UNAVAILABLE, address_,
                round_, replayStream);
            return false;
        }
        std::weak_ptr<SmallGraphRequest> weak = shared_from_this();
        ticket_ = HostCompletion::Append(stream, [weak] {
            if (auto held = weak.lock()) {
                held->Cancel();
            }
        });
        busy_ = true;
        published_ = false;
        deadline_ = NowMicros() + uint64_t(HostCompletionBudgetMs()) * 1000U;
        struct Round final : ProgressTask {
            explicit Round(std::shared_ptr<SmallGraphRequest> value) : request(std::move(value)) {}
            std::shared_ptr<SmallGraphRequest> request;
            bool Step() override { return request->Step(); }
            bool Waiting() const override { return true; }
        };
        if (!executor_.Enqueue(std::make_shared<Round>(shared_from_this()))) {
            LogCopy(
                log_, "RUN", "small-graph", "refuse", "executor-unavailable", RT_ERROR_SECURE_MEMCPY_UNAVAILABLE,
                address_, round_, replayStream);
            busy_ = false;
            cancelled_ = true;
            ticket_->Finish(RT_ERROR_SECURE_MEMCPY_UNAVAILABLE);
            return false;
        }
        ++round_;
        replayStream_ = replayStream;
        LogCopy(
            log_, "RUN", "small-graph", "activate", "worker-enqueued", RT_ERROR_NONE, address_, round_, replayStream_);
        return true;
    }
    void Submitted()
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        submitted_ = true;
    }
    void CancelReplay() override { Cancel(); }
    void Cancel() { CancelWithProof(false); }
    void CancelWithProof(bool stopped, bool releaseCapture = false)
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        cancelled_ = true;
        // The Host lock is a business-memory fence: no worker can touch user storage after Cancel returns.
        quarantine_ = !stopped && submitted_;
        if (busy_) {
            Abort();
            if (ticket_) {
                ticket_->Finish(RT_ERROR_SECURE_MEMCPY_UNAVAILABLE);
            }
        }
        // Capture retains its allocation until graph teardown supplies the actual Device proof.
        if (releaseCapture) {
            ReleaseBuffers();
        }
    }
    void ReleaseCapture(bool stopped) override { CancelWithProof(stopped, true); }
    bool Step()
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        try {
            return StepLocked();
        } catch (...) {
            return Fail();
        }
    }
    bool StepLocked()
    {
        if (cancelled_) {
            busy_ = false;
            return true;
        }
        if (NowMicros() >= deadline_) {
            return Fail();
        }
        const bool h2d = plan_.direction == Direction::kH2D;
        // H2D must wait before reading business input. D2H may allow private Device production
        // immediately, but still gates all Host delivery on preceding Host access.
        if (h2d && !published_ && ticket_->previous) {
            const auto dependency = ticket_->previous->QueryHostAccess();
            if (dependency == RT_ERROR_STREAM_NOT_COMPLETE) {
                return false;
            }
            if (dependency != RT_ERROR_NONE) {
                return Fail();
            }
        }
        if (!published_) {
            if (h2d) {
                HostNonceSource nonces;
                if (FrameSeal(
                        key_, nonces, reinterpret_cast<void*>(plan_.srcAddr), plan_.totalLength, host_,
                        FrameSize(plan_.totalLength), address_, round_, plan_.direction) != kStatusOk ||
                    !transport_.ToDevice(storage_.DeviceFrame(), host_, FrameSize(plan_.totalLength))) {
                    return Fail();
                }
            }
            // READY is separate: all preceding synchronous frame/metadata writes must have completed.
            if (!Publish(kCopyReady)) {
                return Fail();
            }
            published_ = true;
            if (h2d) {
                ticket_->MarkHostAccessReady();
            }
            executor_.Wake();
        }
        if (!h2d && ticket_->previous) {
            const auto dependency = ticket_->previous->QueryHostAccess();
            if (dependency == RT_ERROR_STREAM_NOT_COMPLETE) {
                return false;
            }
            if (dependency != RT_ERROR_NONE) {
                return Fail();
            }
        }
        uint64_t state = 0;
        if (!transport_.FromDevice(&state, address_ + offsetof(SmallGraphDescriptor, state), sizeof(state))) {
            return Fail();
        }
        if (!IsComplete(state)) {
            return false;
        }
        const int32_t status = CompletionStatus(state);
        if (status != kStatusOk) {
            LogCopy(log_, "FAIL", "small-graph", "refuse", "device-status", status, address_, round_, replayStream_);
            return Complete(RT_ERROR_SECURE_MEMCPY_UNAVAILABLE);
        }
        if (!h2d) {
            if (!transport_.FromDevice(host_, storage_.DeviceFrame(), FrameSize(plan_.totalLength)) ||
                FrameUnseal(
                    key_, host_, FrameSize(plan_.totalLength), reinterpret_cast<void*>(plan_.dstAddr),
                    plan_.totalLength, address_, round_, plan_.direction) != kStatusOk) {
                return Fail();
            }
        }
        return Complete(RT_ERROR_NONE);
    }

private:
    void ReleaseBuffers()
    {
        storage_.Release(quarantine_);
        host_ = nullptr;
    }
    bool Publish(uint64_t state)
    {
        return transport_.ToDevice(address_ + offsetof(SmallGraphDescriptor, state), &state, sizeof(state));
    }
    void Abort()
    {
        if (!published_) {
            const int32_t status = kStatusInternal;
            if (transport_.ToDevice(address_ + offsetof(SmallGraphDescriptor, status), &status, sizeof(status))) {
                (void)Publish(kCopyReady);
            }
            published_ = true;
        }
    }
    bool Fail()
    {
        LogCopy(
            log_, "FAIL", "small-graph", "refuse", "small-graph-progress", kStatusInternal, address_, round_,
            replayStream_);
        quarantine_ = submitted_;
        Abort();
        return Complete(RT_ERROR_SECURE_MEMCPY_UNAVAILABLE);
    }
    bool Complete(rtError_t error)
    {
        busy_ = false;
        if (error != RT_ERROR_NONE) {
            cancelled_ = true;
        }
        LogCopy(
            log_, "DONE", "small-graph", error == RT_ERROR_NONE ? "complete" : "refuse",
            quarantine_ ? "device-quarantined" : "host-completion", error, address_, round_, replayStream_);
        ticket_->Finish(error);
        return true;
    }
    Key key_;
    TransferPlan plan_;
    ProgressExecutor& executor_;
    RuntimeTransport transport_;
    SmallGraphStorage storage_;
    void* host_ = nullptr;
    uint64_t address_ = 0, deadline_ = 0, round_ = 0;
    std::int32_t replayStream_ = -1;
    mutable std::mutex mutex_;
    std::shared_ptr<HostTicket> ticket_;
    const CopyLogContext log_;
    bool busy_ = false, cancelled_ = false, quarantine_ = false, published_ = false, submitted_ = false;
};
SmallGraphQueue::SmallGraphQueue(
    cce::runtime::Driver* driver, uint32_t id, const Key& key, Dispatch& dispatch, ProgressExecutor& executor,
    std::mutex& submissionMutex)
    : driver_(driver), deviceId_(id), key_(key), dispatch_(dispatch), executor_(executor), mutex_(submissionMutex)
{}
SmallGraphQueue::~SmallGraphQueue()
{
    Shutdown();
    volatile auto* bytes = reinterpret_cast<volatile uint8_t*>(&key_);
    for (size_t i = 0; i < sizeof(key_); ++i) {
        bytes[i] = 0;
    }
}
rtError_t SmallGraphQueue::Copy(
    const TransferPlan& plan, cce::runtime::Stream* stream, cce::runtime::CaptureModel* model,
    const CopyLogContext& log)
{
    if (!driver_ || !stream || !model || FrameSize(plan.totalLength) == 0 || plan.srcAddr == 0 || plan.dstAddr == 0 ||
        plan.srcAddr > UINTPTR_MAX - (plan.totalLength - 1U) || plan.dstAddr > UINTPTR_MAX - (plan.totalLength - 1U)) {
        return RT_ERROR_INVALID_VALUE;
    }
    const std::lock_guard<std::mutex> lock(mutex_);
    if (closed_) {
        return RT_ERROR_SECURE_MEMCPY_UNAVAILABLE;
    }
    auto request = std::make_shared<SmallGraphRequest>(driver_, deviceId_, key_, plan, executor_, log);
    if (!request->Allocate()) {
        return RT_ERROR_MEMORY_ALLOCATION;
    }
    requests_.erase(
        std::remove_if(
            requests_.begin(), requests_.end(), [](const std::weak_ptr<SmallGraphRequest>& p) { return p.expired(); }),
        requests_.end());
    requests_.push_back(request);
    const auto added = model->AddSecureDmaResource(request);
    if (added != RT_ERROR_NONE) {
        return added;
    }
    LogCopy(log, "SETUP", "small-graph", "prepared", "buffer-ready", RT_ERROR_NONE, request->Address());
    // Retain possible device targets BEFORE a potentially partially accepted submission.
    request->Submitted();
    try {
        TaskSubmitLogScope submissionLog(log, request->Address());
        if (dispatch_.SubmitValueWait(stream, request->Address() + offsetof(SmallGraphDescriptor, state), kCopyReady) !=
                kStatusOk ||
            dispatch_.SubmitOperator(stream, request->Address(), OperatorKind::kSmallGraph) != kStatusOk) {
            request->Cancel();
            closed_ = true;
            return RT_ERROR_SECURE_MEMCPY_UNAVAILABLE;
        }
    } catch (...) {
        request->Cancel();
        closed_ = true;
        return RT_ERROR_MEMORY_ALLOCATION;
    }
    return RT_ERROR_NONE;
}
void SmallGraphQueue::Shutdown()
{
    const std::lock_guard<std::mutex> lock(mutex_);
    closed_ = true;
    for (auto& weak : requests_) {
        if (auto held = weak.lock()) {
            held->Cancel();
        }
    }
    requests_.clear();
}
} // namespace secure_dma
