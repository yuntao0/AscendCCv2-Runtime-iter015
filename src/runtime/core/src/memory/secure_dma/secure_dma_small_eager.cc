// Copyright (c) 2026 Huawei Technologies Co., Ltd.
#include "memory/secure_dma/secure_dma_small_eager.h"
#include "memory/secure_dma/secure_dma_small_eager_protocol.h"
#include "memory/secure_dma/secure_dma_completion.h"
#include "memory/secure_dma/secure_dma_log.h"
#include "drv/driver.hpp"
#include "stream.hpp"
#include <algorithm>
namespace secure_dma {
namespace {
CopyLogContext DiagnosticContext(const EagerSmallLogContext& log, Direction direction)
{
    CopyLogContext copy;
    copy.serial = log.serial;
    copy.bytes = log.bytes;
    copy.device = log.device;
    copy.context = log.context;
    copy.stream = log.stream;
    copy.synchronous = log.synchronous;
    copy.direction = static_cast<std::uint32_t>(direction);
    copy.plainSlice = log.bytes;
    copy.wireFrame = SecureSlotSize(log.bytes);
    return copy;
}
} // namespace
// A single executor job owns the entire one-shot Host flow. No capture or fragment state.
class EagerSmallRequest final : public ProgressTask, public std::enable_shared_from_this<EagerSmallRequest> {
public:
    EagerSmallRequest(
        cce::runtime::Driver* driver, std::uint32_t id, const Key& key, const TransferPlan& plan,
        ProgressExecutor& executor, const EagerSmallLogContext& log)
        : driver_(driver),
          deviceId_(id),
          key_(key),
          plan_(plan),
          executor_(executor),
          transport_(driver, log.serial),
          log_(log)
    {}
    ~EagerSmallRequest() override
    {
        volatile auto* bytes = reinterpret_cast<volatile std::uint8_t*>(&key_);
        for (std::size_t i = 0; i < sizeof(key_); ++i) {
            bytes[i] = 0;
        }
        ReleaseBuffers();
    }
    bool Allocate()
    {
        const auto wire = SecureSlotSize(plan_.totalLength);
        if (wire > SIZE_MAX - sizeof(EagerSmallDescriptor) - 63U ||
            driver_->DevMemAlloc(&deviceBase_, sizeof(EagerSmallDescriptor) + wire + 63U, RT_MEMORY_HBM, deviceId_) !=
                RT_ERROR_NONE ||
            !deviceBase_ || driver_->HostMemAlloc(&host_, wire, deviceId_) != RT_ERROR_NONE || !host_) {
            return false;
        }
        if (reinterpret_cast<std::uintptr_t>(deviceBase_) > UINTPTR_MAX - 63U) {
            return false;
        }
        address_ = (reinterpret_cast<std::uintptr_t>(deviceBase_) + 63U) & ~std::uintptr_t(63U);
        EagerSmallDescriptor ctrl{};
        ctrl.magic = kSmallEagerMagic;
        ctrl.direction = static_cast<std::uint32_t>(plan_.direction);
        ctrl.deviceAddr = plan_.direction == Direction::kH2D ? plan_.dstAddr : plan_.srcAddr;
        ctrl.deviceSlotAddr = address_ + sizeof(ctrl);
        ctrl.totalLength = static_cast<std::uint32_t>(plan_.totalLength);
        ctrl.stateAndResult = kSmallEmpty;
        HostNonceSource nonces;
        return (plan_.direction != Direction::kD2H || nonces.Next(ctrl.d2hNonce)) &&
               transport_.ToDevice(address_, &ctrl, sizeof(ctrl));
    }
    std::uint64_t Address() const { return address_; }
    void Submitted()
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        submitted_ = true;
    }
    bool Start(cce::runtime::Stream* stream)
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        std::weak_ptr<EagerSmallRequest> weak = shared_from_this();
        ticket_ = HostCompletion::Append(stream, [weak] {
            if (auto held = weak.lock()) {
                held->Cancel();
            }
        });
        busy_ = true;
        deadline_ = NowMicros() + std::uint64_t(HostCompletionBudgetMs()) * 1000U;
        if (!executor_.Enqueue(shared_from_this())) {
            busy_ = false;
            cancelled_ = true;
            ticket_->Finish(RT_ERROR_SECURE_MEMCPY_UNAVAILABLE);
            return false;
        }
        return true;
    }
    void Cancel()
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        // This lock fences all Host business accesses before cancellation returns.
        cancelled_ = true;
        quarantine_ = submitted_;
        if (busy_) {
            AbortH2D();
            if (ticket_) {
                ticket_->Finish(RT_ERROR_SECURE_MEMCPY_UNAVAILABLE);
            }
        }
        ReleaseBuffers();
    }
    bool Step() override
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        try {
            return StepLocked();
        } catch (...) {
            return Fail();
        }
    }
    bool Waiting() const override { return true; }

private:
    bool StepLocked()
    {
        if (cancelled_) {
            busy_ = false;
            return true;
        }
        if (NowMicros() >= deadline_) {
            return Fail();
        }
        // 007 order: gate business input/output, while D2H Device production is independent.
        if (!published_ && ticket_->previous) {
            const auto dependency = ticket_->previous->QueryHostAccess();
            if (dependency == RT_ERROR_STREAM_NOT_COMPLETE) {
                return false;
            }
            if (dependency != RT_ERROR_NONE) {
                return Fail();
            }
        }
        const bool h2d = plan_.direction == Direction::kH2D;
        const auto wire = SecureSlotSize(plan_.totalLength);
        if (h2d && !published_) {
            HostNonceSource nonces;
            std::size_t used = 0U;
            if (SecureSeal(
                    key_, nonces, reinterpret_cast<const void*>(plan_.srcAddr), plan_.totalLength, host_, wire,
                    &used) != kStatusOk ||
                used != wire || !transport_.ToDevice(Slot(), host_, used)) {
                return Fail();
            }
            // Ciphertext and CTR1 nonce finish uploading before the ownership publication.
            if (!Publish(kSmallFull)) {
                return Fail();
            }
            published_ = true;
            ticket_->MarkHostAccessReady();
            executor_.Wake();
        }
        std::uint64_t word = 0U;
        if (!transport_.FromDevice(&word, address_ + offsetof(EagerSmallDescriptor, stateAndResult), sizeof(word))) {
            return Fail();
        }
        if (SmallPhase(word) != (h2d ? kSmallEmpty : kSmallFull)) {
            return false;
        }
        if (SmallStatus(word) != kStatusOk) {
            LogFailure(log_.serial, "small-eager-device", SmallStatus(word), "terminal Device result");
            return Complete(RT_ERROR_SECURE_MEMCPY_UNAVAILABLE);
        }
        if (!h2d &&
            (!transport_.FromDevice(host_, Slot(), wire) ||
             SecureUnseal(key_, host_, wire, reinterpret_cast<void*>(plan_.dstAddr), plan_.totalLength) != kStatusOk ||
             !Publish(kSmallEmpty))) {
            return Fail();
        }
        return Complete(RT_ERROR_NONE);
    }
    std::uint64_t Slot() const { return address_ + sizeof(EagerSmallDescriptor); }
    bool Publish(std::uint32_t phase)
    {
        const auto word = PackSmallCompletion(phase, kStatusOk);
        return transport_.ToDevice(address_ + offsetof(EagerSmallDescriptor, stateAndResult), &word, sizeof(word));
    }
    void AbortH2D()
    {
        if (plan_.direction == Direction::kH2D && !published_) {
            const std::int32_t status = kStatusInternal;
            if (transport_.ToDevice(address_ + offsetof(EagerSmallDescriptor, abortStatus), &status, sizeof(status))) {
                (void)Publish(kSmallFull);
            }
            published_ = true;
        }
    }
    bool Fail()
    {
        LogFailure(log_.serial, "small-eager-progress", kStatusInternal, "unproven Device target quarantined");
        quarantine_ = submitted_;
        AbortH2D();
        return Complete(RT_ERROR_SECURE_MEMCPY_UNAVAILABLE);
    }
    bool Complete(rtError_t error)
    {
        busy_ = false;
        if (error != RT_ERROR_NONE) {
            cancelled_ = true;
        }
        if (LogEnabled(error == RT_ERROR_NONE ? LogLevel::kInfo : LogLevel::kError)) {
            LogCopy(
                DiagnosticContext(log_, plan_.direction), "DONE", "small-eager",
                error == RT_ERROR_NONE ? "complete" : "refuse", quarantine_ ? "device-quarantined" : "host-completion",
                error, address_);
        }
        ReleaseBuffers();
        ticket_->Finish(error);
        return true;
    }
    void ReleaseBuffers()
    {
        if (host_) {
            (void)driver_->HostMemFree(host_);
            host_ = nullptr;
        }
        if (deviceBase_) {
            if (!quarantine_) {
                (void)driver_->DevMemFree(deviceBase_, deviceId_);
            }
            deviceBase_ = nullptr;
        }
    }
    cce::runtime::Driver* driver_;
    std::uint32_t deviceId_;
    Key key_;
    TransferPlan plan_;
    ProgressExecutor& executor_;
    RuntimeTransport transport_;
    const EagerSmallLogContext log_;
    void* deviceBase_ = nullptr;
    void* host_ = nullptr;
    std::uint64_t address_ = 0, deadline_ = 0;
    std::mutex mutex_;
    std::shared_ptr<HostTicket> ticket_;
    bool busy_ = false, cancelled_ = false, quarantine_ = false, published_ = false, submitted_ = false;
};
EagerSmallQueue::EagerSmallQueue(
    cce::runtime::Driver* driver, std::uint32_t id, const Key& key, Dispatch& dispatch, ProgressExecutor& executor,
    std::mutex& submissionMutex)
    : driver_(driver),
      deviceId_(id),
      key_(key),
      dispatch_(dispatch),
      executor_(executor),
      submissionMutex_(submissionMutex)
{}
EagerSmallQueue::~EagerSmallQueue()
{
    Shutdown();
    volatile auto* bytes = reinterpret_cast<volatile std::uint8_t*>(&key_);
    for (std::size_t i = 0; i < sizeof(key_); ++i) {
        bytes[i] = 0;
    }
}
rtError_t EagerSmallQueue::Copy(const TransferPlan& plan, cce::runtime::Stream* stream, const EagerSmallLogContext& log)
{
    if (!driver_ || !stream || plan.totalLength == 0U || plan.totalLength > UINT32_MAX || !plan.srcAddr ||
        !plan.dstAddr || plan.totalLength > UINTPTR_MAX || plan.srcAddr > UINTPTR_MAX - (plan.totalLength - 1U) ||
        plan.dstAddr > UINTPTR_MAX - (plan.totalLength - 1U)) {
        return RT_ERROR_INVALID_VALUE;
    }
    if (plan.direction == Direction::kH2D && HostCompletion::HasHostProducer(stream)) {
        return RT_ERROR_SECURE_MEMCPY_UNAVAILABLE;
    }
    const std::lock_guard<std::mutex> lock(submissionMutex_);
    if (closed_) {
        return RT_ERROR_SECURE_MEMCPY_UNAVAILABLE;
    }
    auto request = std::make_shared<EagerSmallRequest>(driver_, deviceId_, key_, plan, executor_, log);
    if (!request->Allocate()) {
        return RT_ERROR_MEMORY_ALLOCATION;
    }
    requests_.erase(
        std::remove_if(
            requests_.begin(), requests_.end(), [](const std::weak_ptr<EagerSmallRequest>& p) { return p.expired(); }),
        requests_.end());
    requests_.push_back(request);
    request->Submitted();
    try {
        if (!request->Start(stream)) {
            request->Cancel();
            return RT_ERROR_SECURE_MEMCPY_UNAVAILABLE;
        }
        const auto submit = [&] {
            return dispatch_.SubmitValueWait(
                       stream, request->Address() + offsetof(EagerSmallDescriptor, stateAndResult),
                       plan.direction == Direction::kH2D ? kSmallFull : kSmallEmpty) == kStatusOk &&
                   dispatch_.SubmitOperator(stream, request->Address(), OperatorKind::kSmallEager) == kStatusOk;
        };
        bool accepted;
        if (LogEnabled(LogLevel::kInfo)) {
            const auto diagnostic = DiagnosticContext(log, plan.direction);
            LogCopy(diagnostic, "SETUP", "small-eager", "prepared", "buffer-ready", RT_ERROR_NONE, request->Address());
            TaskSubmitLogScope scope(diagnostic, request->Address());
            accepted = submit();
        } else {
            accepted = submit();
        }
        if (!accepted) {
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
void EagerSmallQueue::Shutdown()
{
    const std::lock_guard<std::mutex> lock(submissionMutex_);
    closed_ = true;
    for (auto& weak : requests_) {
        if (auto held = weak.lock()) {
            held->Cancel();
        }
    }
    requests_.clear();
}
} // namespace secure_dma
