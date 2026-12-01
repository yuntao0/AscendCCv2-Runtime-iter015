// Copyright (c) 2026 Huawei Technologies Co., Ltd.
#include "memory/secure_dma/secure_dma_large_copy.h"
#include "memory/secure_dma/secure_dma_large_storage.h"
#include "memory/secure_dma/secure_dma_large_protocol.h"
#include "memory/secure_dma/secure_dma_completion.h"
#include "memory/secure_dma/secure_dma_capture_resource.h"
#include "model/capture_model.hpp"
#include "stream.hpp"
#include "drv/driver.hpp"
#include <algorithm>
#include <array>
#include <condition_variable>
#include <cstdio>
#include <utility>
#include <unistd.h>

namespace secure_dma {
using namespace large;
namespace {
constexpr size_t kHostBuffers = 4U;
constexpr uint64_t kNoSlice = UINT64_MAX;
void WipeKey(Key& key)
{
    volatile auto* bytes = reinterpret_cast<volatile uint8_t*>(&key);
    for (size_t i = 0; i < sizeof(key); ++i) {
        bytes[i] = 0;
    }
}
} // namespace

class LargeCopyRequest final : public CaptureResource, public std::enable_shared_from_this<LargeCopyRequest> {
public:
    LargeCopyRequest(
        cce::runtime::Driver* driver, uint32_t deviceId, const Key& key, const TransferPlan& plan, uint64_t sliceBytes,
        ProgressExecutor& computeExecutor, ProgressExecutor& transportExecutor, size_t cryptoWorkers,
        const CopyLogContext& log, bool captured)
        : deviceId_(deviceId),
          key_(key),
          plan_(plan),
          sliceBytes_(sliceBytes),
          count_(1U + (plan.totalLength - 1U) / sliceBytes),
          computeExecutor_(computeExecutor),
          transportExecutor_(transportExecutor),
          cryptoJobs_(std::min<uint64_t>(count_, std::min(cryptoWorkers, kHostBuffers))),
          transport_(driver, log.serial),
          storage_(driver, deviceId, log.serial),
          log_(log),
          captured_(captured)
    {}
    ~LargeCopyRequest() override
    {
        ReleaseBuffers();
        WipeKey(key_);
    }

    bool Allocate()
    {
        if (!storage_.Allocate(plan_, sliceBytes_, count_, slots_.size(), hosts_.size())) {
            return false;
        }
        address_ = storage_.Address();
        for (size_t i = 0; i < slots_.size(); ++i) {
            slots_[i].memory = reinterpret_cast<void*>(storage_.DeviceFrame(i));
        }
        for (size_t i = 0; i < hosts_.size(); ++i) {
            hosts_[i].memory = storage_.HostFrame(i);
        }
        return true;
    }

    rtError_t Submit(cce::runtime::Stream* stream, Dispatch& dispatch)
    {
        {
            const std::lock_guard<std::mutex> lock(mutex_);
            if (stopping_ || done_) {
                return RT_ERROR_SECURE_MEMCPY_UNAVAILABLE;
            }
            submitting_ = true;
            // Capture only records tasks. Eager must start workers before finite native admission.
            if (!captured_ && !StartRoundLocked(stream)) {
                submitting_ = false;
                SettleLocked();
                return error_;
            }
        }
        LogCopy(
            log_, "SETUP", "large-pipeline", "prepared", captured_ ? "graph-node-owned" : "request-owned",
            RT_ERROR_NONE, address_, round_);
        rtError_t submissionError = RT_ERROR_NONE;
        try {
            for (uint64_t i = 0; i < count_; ++i) {
                {
                    const std::lock_guard<std::mutex> lock(mutex_);
                    if (stopping_) {
                        break;
                    }
                    // Include the current target before calling a potentially blocking/partially
                    // accepted submission. Cancellation can abort this wait while the call blocks.
                    attempted_ = i + 1U;
                }
                TaskSubmitLogScope submissionLog(log_, Address(i));
                if (dispatch.SubmitValueWait(stream, Address(i) + offsetof(LargeCopyDescriptor, state), kCopyReady) !=
                        kStatusOk ||
                    dispatch.SubmitOperator(stream, Address(i), OperatorKind::kLarge) != kStatusOk) {
                    submissionError = RT_ERROR_SECURE_MEMCPY_UNAVAILABLE;
                    break;
                }
                LogCopy(
                    log_, "SUBMIT", "large-pipeline", "submitted", "slice-ready-wait", RT_ERROR_NONE, Address(i),
                    round_);
            }
        } catch (...) {
            submissionError = RT_ERROR_MEMORY_ALLOCATION;
        }
        std::unique_lock<std::mutex> lock(mutex_);
        submitting_ = false;
        if (submissionError != RT_ERROR_NONE) {
            StopLocked(submissionError);
        } else if (captured_ && !stopping_) {
            captureReady_ = true;
            done_ = true; // An idle captured node has no Host round until graph execution activates it.
        } else {
            SettleLocked();
        }
        changed_.notify_all();
        if (stopping_) {
            // Failure returns only after independently executing Host accesses have stopped.
            changed_.wait(lock, [this] { return done_; });
            return error_;
        }
        return RT_ERROR_NONE;
    }

    bool RequiresHostActivation() const override { return true; }
    bool RequiresExclusiveReplay() const override { return true; }
    bool RequiresDeviceCompletion() const override { return true; }
    bool CanActivate() const override
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        return captured_ && captureReady_ && done_ && !stopping_ && !released_;
    }
    bool Activate(cce::runtime::Stream* stream) override
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        if (!stream || !captured_ || !captureReady_ || !done_ || stopping_ || released_ ||
            HostCompletion::HasHostProducer(stream)) {
            return false;
        }
        return StartRoundLocked(stream);
    }
    void CancelReplay() override { Cancel(); }
    void ReleaseCapture(bool executionStopped) override
    {
        Cancel();
        const std::lock_guard<std::mutex> lock(mutex_);
        // A captured SQ may still contain our addresses even if the last Host round finished.
        // Keep Device targets unless graph teardown proves that it can no longer execute them.
        quarantine_ = !executionStopped && attempted_ != 0U;
        ReleaseBuffers();
        released_ = true;
    }
    void Cancel(uint64_t round = 0)
    {
        std::unique_lock<std::mutex> lock(mutex_);
        if (round != 0 && round != round_) {
            return;
        }
        if (done_) {
            if (captured_) {
                stopping_ = true;
            }
            return;
        }
        stopping_ = true;
        error_ = RT_ERROR_SECURE_MEMCPY_UNAVAILABLE;
        // Join active Host work first, then abort accepted waits BEFORE joining submission. Native
        // admission itself may be waiting for those waits to retire; reversing this order deadlocks.
        changed_.wait(lock, [this] { return active_ == 0U; });
        SettleLocked();
        changed_.wait(lock, [this] { return !submitting_; });
        SettleLocked();
        WakeWorkers();
    }

private:
    bool StartRoundLocked(cce::runtime::Stream* stream)
    {
        done_ = false;
        if (round_ == UINT64_MAX) {
            StopLocked(RT_ERROR_SECURE_MEMCPY_UNAVAILABLE);
            return false;
        }
        ++round_;
        replayStream_ = captured_ ? stream->Id_() : -1;
        next_ = cryptoClaimed_ = cryptoCompleted_ = retired_ = abortedThrough_ = 0;
        dependencyReady_ = false;
        for (auto& slot : slots_) {
            slot.slice = kNoSlice;
        }
        for (auto& host : hosts_) {
            host.slice = kNoSlice;
            host.state = HostState::kFree;
        }
        // COMPLETE blocks the captured exact-READY wait until this round publishes its frame.
        // Device owns the nonce and expected round after Allocate; never reset capture-time metadata.
        try {
            std::weak_ptr<LargeCopyRequest> weak = shared_from_this();
            const uint64_t round = round_;
            ticket_ = HostCompletion::Append(stream, [weak, round] {
                if (auto held = weak.lock()) {
                    held->Cancel(round);
                }
            });
            RefreshDeadlineLocked();
            struct Job final : ProgressTask {
                Job(std::shared_ptr<LargeCopyRequest> value, bool cpu, uint64_t generation)
                    : request(std::move(value)), crypto(cpu), round(generation)
                {}
                std::shared_ptr<LargeCopyRequest> request;
                bool crypto;
                uint64_t round;
                bool Step() override { return request->Step(crypto, round); }
                bool Waiting() const override { return true; }
            };
            for (size_t i = 0; i < cryptoJobs_; ++i) {
                if (!computeExecutor_.Enqueue(std::make_shared<Job>(shared_from_this(), true, round))) {
                    StopLocked(RT_ERROR_SECURE_MEMCPY_UNAVAILABLE);
                    return false;
                }
            }
            if (!transportExecutor_.Enqueue(std::make_shared<Job>(shared_from_this(), false, round))) {
                StopLocked(RT_ERROR_SECURE_MEMCPY_UNAVAILABLE);
                return false;
            }
        } catch (...) {
            StopLocked(RT_ERROR_MEMORY_ALLOCATION);
            return false;
        }
        LogCopy(
            log_, "RUN", "large-pipeline", "activate", "workers-enqueued", RT_ERROR_NONE, address_, round_,
            replayStream_);
        return true;
    }
    enum class HostState { kFree, kWorking, kCipher };
    struct HostBuffer {
        void* memory = nullptr;
        uint64_t slice = kNoSlice;
        HostState state = HostState::kFree;
    };
    struct DeviceSlot {
        void* memory = nullptr;
        uint64_t slice = kNoSlice;
    };
    bool H2D() const { return plan_.direction == Direction::kH2D; }
    uint64_t Length(uint64_t i) const { return std::min(sliceBytes_, plan_.totalLength - i * sliceBytes_); }
    uint64_t Address(uint64_t i) const { return address_ + i * sizeof(LargeCopyDescriptor); }
    uint64_t Payload(uint64_t i) const { return reinterpret_cast<uint64_t>(slots_[i % 2U].memory); }
    bool Publish(uint64_t i, uint64_t state)
    {
        return transport_.ToDevice(Address(i) + offsetof(LargeCopyDescriptor, state), &state, sizeof(state));
    }
    void WakeWorkers()
    {
        computeExecutor_.Wake();
        transportExecutor_.Wake();
    }

    bool Step(bool crypto, uint64_t round)
    {
        {
            const std::lock_guard<std::mutex> lock(mutex_);
            if (round != round_ || done_) {
                return true;
            }
            if (stopping_) {
                SettleLocked();
                return true;
            }
            if (!dependencyReady_) {
                const auto dependency = ticket_->previous ? ticket_->previous->QueryHostAccess() : RT_ERROR_NONE;
                if (dependency == RT_ERROR_NONE) {
                    dependencyReady_ = true;
                    RefreshDeadlineLocked();
                } else if (dependency != RT_ERROR_STREAM_NOT_COMPLETE) {
                    StopLocked(RT_ERROR_SECURE_MEMCPY_UNAVAILABLE);
                    return true;
                }
            }
            // A predecessor owns its own progress/error budget. Its healthy work may legitimately
            // keep this request's Host frontier pending for longer than our local stall budget.
            if (dependencyReady_ && NowMicros() >= deadline_) {
                StopLocked(RT_ERROR_SECURE_MEMCPY_UNAVAILABLE);
                return true;
            }
            ++active_;
        }
        bool healthy = false;
        try {
            healthy = crypto ? CryptoStep() : TransportStep();
        } catch (...) {
            healthy = false;
        }
        const std::lock_guard<std::mutex> lock(mutex_);
        if (!healthy) {
            stopping_ = true;
            error_ = RT_ERROR_SECURE_MEMCPY_UNAVAILABLE;
        }
        --active_;
        SettleLocked();
        changed_.notify_all();
        return stopping_ || done_;
    }

    bool DependencyReady(bool& ready)
    {
        const auto status = ticket_->previous ? ticket_->previous->QueryHostAccess() : RT_ERROR_NONE;
        ready = status == RT_ERROR_NONE;
        return ready || status == RT_ERROR_STREAM_NOT_COMPLETE;
    }

    bool CryptoStep()
    {
        bool ready = false;
        if (!DependencyReady(ready)) {
            return false;
        }
        if (!ready) {
            return true;
        }
        HostBuffer* selected = nullptr;
        uint64_t slice = 0;
        {
            const std::lock_guard<std::mutex> lock(mutex_);
            if (stopping_ || cryptoClaimed_ == count_) {
                return true;
            }
            for (auto& host : hosts_) {
                if ((H2D() && host.state == HostState::kFree) || (!H2D() && host.state == HostState::kCipher)) {
                    selected = &host;
                    break;
                }
            }
            if (!selected) {
                return true;
            }
            // Reserve a distinct slice and its Host buffer before releasing the lock. Completed
            // crypto may be out of order; only the transport job publishes H2D in slice order.
            slice = H2D() ? cryptoClaimed_ : selected->slice;
            ++cryptoClaimed_;
            selected->slice = slice;
            selected->state = HostState::kWorking;
        }
        bool ok;
        if (H2D()) {
            HostNonceSource nonces;
            ok = FrameSeal(
                     key_, nonces, reinterpret_cast<const void*>(plan_.srcAddr + slice * sliceBytes_), Length(slice),
                     selected->memory, FrameSize(Length(slice)), Address(slice), round_, plan_.direction) == kStatusOk;
        } else {
            ok = FrameUnseal(
                     key_, selected->memory, FrameSize(Length(slice)),
                     reinterpret_cast<void*>(plan_.dstAddr + slice * sliceBytes_), Length(slice), Address(slice),
                     round_, plan_.direction) == kStatusOk;
        }
        {
            const std::lock_guard<std::mutex> lock(mutex_);
            if (!ok) {
                return false;
            }
            selected->state = H2D() ? HostState::kCipher : HostState::kFree;
            ++cryptoCompleted_;
            RefreshDeadlineLocked();
            if (H2D() && cryptoCompleted_ == count_) {
                ticket_->MarkHostAccessReady();
            }
        }
        LogCopy(
            log_, "PROGRESS", "large-pipeline", "crypto", H2D() ? "sealed" : "delivered", RT_ERROR_NONE, Address(slice),
            round_, replayStream_);
        WakeWorkers();
        return true;
    }

    bool TransportStep()
    {
        // Only this job owns slot occupancy and transport order. Crypto sees only the Host buffers.
        for (auto& slot : slots_) {
            const uint64_t slice = slot.slice;
            // Drain in slice order so later ciphertext cannot fill all Host buffers ahead of a missing prefix.
            if (slice == kNoSlice || (!H2D() && slice != retired_)) {
                continue;
            }
            HostBuffer* downloaded = nullptr;
            if (!H2D()) {
                const std::lock_guard<std::mutex> lock(mutex_);
                if (stopping_) {
                    return true;
                }
                for (auto& host : hosts_) {
                    if (host.state == HostState::kFree) {
                        downloaded = &host;
                        break;
                    }
                }
                // With no destination capacity, even a completed frame cannot be drained yet.
                // Crypto completion wakes the mover; avoid repeated control DMA while it is busy.
                if (!downloaded) {
                    continue;
                }
                downloaded->state = HostState::kWorking;
                downloaded->slice = slice;
            }
            uint64_t state = 0;
            if (!transport_.FromDevice(&state, Address(slice) + offsetof(LargeCopyDescriptor, state), sizeof(state))) {
                return false;
            }
            if (!IsComplete(state)) {
                if (downloaded) {
                    const std::lock_guard<std::mutex> lock(mutex_);
                    downloaded->state = HostState::kFree;
                }
                continue;
            }
            if (CompletionStatus(state) != kStatusOk) {
                return false;
            }
            if (downloaded) {
                if (!transport_.FromDevice(downloaded->memory, Payload(slice), FrameSize(Length(slice)))) {
                    return false;
                }
                const std::lock_guard<std::mutex> lock(mutex_);
                downloaded->state = HostState::kCipher;
            }
            // The terminal state was the device reader's LAST access; D2H ciphertext is now private.
            slot.slice = kNoSlice;
            {
                const std::lock_guard<std::mutex> lock(mutex_);
                ++retired_;
                RefreshDeadlineLocked();
            }
            LogCopy(
                log_, "PROGRESS", "large-pipeline", "retire", "slot-released", RT_ERROR_NONE, Address(slice), round_,
                replayStream_);
            WakeWorkers();
        }
        if (next_ == count_ || slots_[next_ % 2U].slice != kNoSlice) {
            return true;
        }
        const uint64_t slice = next_;
        HostBuffer* selected = nullptr;
        {
            const std::lock_guard<std::mutex> lock(mutex_);
            if (stopping_) {
                return true;
            }
            if (H2D()) {
                for (auto& host : hosts_) {
                    if (host.state == HostState::kCipher && host.slice == slice) {
                        selected = &host;
                        break;
                    }
                }
                if (!selected) {
                    return true;
                }
                selected->state = HostState::kWorking;
            }
        }
        if (H2D() && !transport_.ToDevice(Payload(slice), selected->memory, FrameSize(Length(slice)))) {
            return false;
        }
        if (!Publish(slice, kCopyReady)) {
            return false;
        }
        slots_[slice % 2U].slice = slice;
        ++next_;
        {
            const std::lock_guard<std::mutex> lock(mutex_);
            if (selected) {
                selected->state = HostState::kFree;
            }
            RefreshDeadlineLocked();
        }
        LogSlice("ready", slice);
        LogCopy(
            log_, "PROGRESS", "large-pipeline", "ready", slice % 2U ? "slot-b" : "slot-a", RT_ERROR_NONE,
            Address(slice), round_, replayStream_);
        WakeWorkers();
        return true;
    }

    // The budget limits lack of useful progress, not total request duration. All workers access
    // this clock only under mutex_; polling an unchanged state never extends the deadline.
    void RefreshDeadlineLocked() { deadline_ = NowMicros() + uint64_t(HostCompletionBudgetMs()) * 1000U; }
    void LogSlice(const char* phase, uint64_t slice) const
    {
        if (!LogEnabled(LogLevel::kInfo)) {
            return;
        }
        (void)std::fprintf(
            stderr,
            "[SECDMA] SLICE pid=%ld xfer=%llu path=large-pipeline phase=%s direction=%s slice=%llu slices=%llu "
            "slice_bytes=%llu capacity=%llu slot=%c slot_addr=0x%llx ctrl=0x%llx device=%u stream=%d "
            "mode=%s model=%lld round=%llu replay_stream=%d\n",
            static_cast<long>(getpid()), static_cast<unsigned long long>(log_.serial), phase, H2D() ? "H2D" : "D2H",
            static_cast<unsigned long long>(slice), static_cast<unsigned long long>(count_),
            static_cast<unsigned long long>(Length(slice)), static_cast<unsigned long long>(sliceBytes_),
            slice % 2U ? 'B' : 'A', static_cast<unsigned long long>(Payload(slice)),
            static_cast<unsigned long long>(Address(slice)), deviceId_, log_.stream, captured_ ? "replay" : "eager",
            static_cast<long long>(log_.model), static_cast<unsigned long long>(round_), replayStream_);
        (void)std::fflush(stderr);
    }
    void StopLocked(rtError_t error)
    {
        stopping_ = true;
        error_ = error;
        SettleLocked();
    }
    void SettleLocked()
    {
        if (done_ || active_ != 0U) {
            return;
        }
        if (stopping_) {
            AbortLocked();
        }
        // No worker may retire request memory while a native Submit call still owns an address.
        if (!submitting_ && (stopping_ || (retired_ == count_ && cryptoCompleted_ == count_))) {
            FinishLocked();
        }
    }
    void AbortLocked()
    {
        quarantine_ = attempted_ != 0U;
        const int32_t status = kStatusInternal;
        // Status-only abort can make an accepted wait executable even when its paired operator
        // submission failed or is blocked. Unproven targets survive until the driver is reset.
        for (uint64_t i = abortedThrough_; i < attempted_; ++i) {
            if (transport_.ToDevice(Address(i) + offsetof(LargeCopyDescriptor, status), &status, sizeof(status))) {
                (void)Publish(i, kCopyReady);
            }
        }
        abortedThrough_ = attempted_;
    }
    void FinishLocked()
    {
        if (done_) {
            return;
        }
        if (stopping_) {
            LogFailure(log_.serial, "large-copy-progress", error_, "request cancelled or failed");
        }
        if (!captured_) {
            ReleaseBuffers();
        }
        done_ = true;
        LogCopy(
            log_, "DONE", "large-pipeline", stopping_ ? "refuse" : "complete",
            quarantine_ ? "device-quarantined" : "host-completion", error_, address_, round_, replayStream_);
        if (ticket_) {
            ticket_->Finish(error_);
        }
        changed_.notify_all();
    }
    void ReleaseBuffers()
    {
        storage_.Release(quarantine_);
        for (auto& host : hosts_) {
            host.memory = nullptr;
        }
        for (auto& slot : slots_) {
            slot.memory = nullptr;
        }
    }

    uint32_t deviceId_;
    Key key_;
    const TransferPlan plan_;
    const uint64_t sliceBytes_, count_;
    ProgressExecutor& computeExecutor_;
    ProgressExecutor& transportExecutor_;
    const size_t cryptoJobs_;
    RuntimeTransport transport_;
    LargeCopyStorage storage_;
    const CopyLogContext log_;
    const bool captured_;
    uint64_t address_ = 0, deadline_ = 0, attempted_ = 0, abortedThrough_ = 0;
    std::array<DeviceSlot, 2> slots_{};
    std::array<HostBuffer, kHostBuffers> hosts_{};
    uint64_t next_ = 0, cryptoClaimed_ = 0, cryptoCompleted_ = 0, retired_ = 0;
    mutable std::mutex mutex_;
    std::condition_variable changed_;
    std::shared_ptr<HostTicket> ticket_;
    size_t active_ = 0;
    bool stopping_ = false, done_ = false, quarantine_ = false, submitting_ = false, dependencyReady_ = false;
    bool captureReady_ = false, released_ = false;
    uint64_t round_ = 0;
    int32_t replayStream_ = -1;
    rtError_t error_ = RT_ERROR_NONE;
};

LargeCopyQueue::LargeCopyQueue(
    cce::runtime::Driver* driver, uint32_t id, const Key& key, Dispatch& dispatch, ProgressExecutor& computeExecutor,
    ProgressExecutor& transportExecutor, size_t cryptoWorkers)
    : driver_(driver),
      deviceId_(id),
      key_(key),
      dispatch_(dispatch),
      computeExecutor_(computeExecutor),
      transportExecutor_(transportExecutor),
      cryptoWorkers_(cryptoWorkers)
{}
LargeCopyQueue::~LargeCopyQueue()
{
    Shutdown();
    WipeKey(key_);
}
rtError_t LargeCopyQueue::Copy(
    const TransferPlan& plan, cce::runtime::Stream* stream, uint64_t sliceBytes, const CopyLogContext& log,
    cce::runtime::CaptureModel* model)
{
    using namespace cce::runtime;
    if (!driver_ || !stream || cryptoWorkers_ == 0U || FrameSize(sliceBytes) == 0U || plan.totalLength <= sliceBytes ||
        plan.srcAddr == 0U || plan.dstAddr == 0U || plan.totalLength > UINTPTR_MAX ||
        plan.srcAddr > UINTPTR_MAX - (plan.totalLength - 1U) || plan.dstAddr > UINTPTR_MAX - (plan.totalLength - 1U) ||
        (plan.direction != Direction::kH2D && plan.direction != Direction::kD2H)) {
        return RT_ERROR_INVALID_VALUE;
    }
    if (!model && plan.direction == Direction::kH2D && HostCompletion::HasHostProducer(stream)) {
        return RT_ERROR_SECURE_MEMCPY_UNAVAILABLE;
    }
    const std::lock_guard<std::mutex> admission(admissionMutex_);
    std::unique_lock<std::mutex> lock(mutex_);
    if (closed_) {
        return RT_ERROR_SECURE_MEMCPY_UNAVAILABLE;
    }
    std::shared_ptr<LargeCopyRequest> request;
    try {
        request = std::make_shared<LargeCopyRequest>(
            driver_, deviceId_, key_, plan, sliceBytes, computeExecutor_, transportExecutor_, cryptoWorkers_, log,
            model != nullptr);
        if (!request->Allocate()) {
            return RT_ERROR_MEMORY_ALLOCATION;
        }
        requests_.erase(
            std::remove_if(
                requests_.begin(), requests_.end(),
                [](const std::weak_ptr<LargeCopyRequest>& p) { return p.expired(); }),
            requests_.end());
        requests_.push_back(request);
        if (model) {
            const auto added = model->AddSecureDmaResource(request);
            if (added != RT_ERROR_NONE) {
                return added;
            }
        }
        lock.unlock(); // Shutdown must be able to cancel a request blocked inside native admission.
        const auto error = request->Submit(stream, dispatch_);
        if (error != RT_ERROR_NONE) {
            lock.lock();
            closed_ = true;
        }
        return error;
    } catch (...) {
        if (lock.owns_lock()) {
            lock.unlock();
        }
        if (request) {
            request->Cancel();
        }
        lock.lock();
        closed_ = true;
        return RT_ERROR_MEMORY_ALLOCATION;
    }
}
void LargeCopyQueue::Shutdown()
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
