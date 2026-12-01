// Copyright (c) 2026 Huawei Technologies Co., Ltd.
#ifndef SECURE_DMA_COMPLETION_H
#define SECURE_DMA_COMPLETION_H
#include "runtime/base.h"
#include "runtime/event.h"
#include "common/internal_error_define.hpp"
#include <atomic>
#include <condition_variable>
#include <chrono>
#include <functional>
#include <memory>
#include <mutex>
namespace secure_dma {
using cce::runtime::RT_ERROR_MEMORY_ALLOCATION;
using cce::runtime::RT_ERROR_STREAM_NOT_COMPLETE;
using cce::runtime::RT_ERROR_EVENT_NOT_COMPLETE;
using cce::runtime::RT_ERROR_STREAM_SYNC_TIMEOUT;
using cce::runtime::RT_ERROR_EVENT_SYNC_TIMEOUT;
using cce::runtime::RT_ERROR_SECURE_MEMCPY_UNAVAILABLE;

// Immutable prefix links survive event re-record and stream destruction.
struct HostTicket {
    explicit HostTicket(std::shared_ptr<HostTicket> before) : previous(std::move(before)) {}
    std::shared_ptr<HostTicket> previous;
    std::shared_ptr<HostTicket> dependency;
    mutable std::mutex mutex;
    mutable std::condition_variable changed;
    std::atomic<rtError_t> result{RT_ERROR_STREAM_NOT_COMPLETE};
    // Following queued Host accesses may proceed before H2D Device consumption completes.
    std::atomic<rtError_t> hostAccess{RT_ERROR_STREAM_NOT_COMPLETE};
    mutable std::atomic<bool> aggregateDone{false};
    void MarkHostAccessReady() {
        const std::lock_guard<std::mutex> lock(mutex);
        if (hostAccess.load(std::memory_order_relaxed) == RT_ERROR_STREAM_NOT_COMPLETE) {
            hostAccess.store(RT_ERROR_NONE, std::memory_order_release);
        }
    }
    void Finish(rtError_t error) {
        const std::lock_guard<std::mutex> lock(mutex);
        if (result.load(std::memory_order_relaxed) == RT_ERROR_STREAM_NOT_COMPLETE) {
            result.store(error, std::memory_order_release);
        }
        if (hostAccess.load(std::memory_order_relaxed) == RT_ERROR_STREAM_NOT_COMPLETE) {
            hostAccess.store(error, std::memory_order_release);
        }
        changed.notify_all();
    }
    rtError_t Query() const;
    rtError_t QueryHostAccess() const;
    rtError_t QueryState(bool hostAccessOnly) const;
    std::function<void()> cancel;
};
// Shared by production Stream/Event wrappers: Host and native waits consume ONE caller deadline.
class HostWaitBudget {
public:
    explicit HostWaitBudget(int32_t timeout) : timeout_(timeout), start_(std::chrono::steady_clock::now()) {}
    int32_t Remaining() const {
        if (timeout_ < 0) { return timeout_; }
        const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now()-start_).count();
        return elapsed >= timeout_ ? 0 : timeout_ - static_cast<int32_t>(elapsed);
    }
private:
    int32_t timeout_;
    std::chrono::steady_clock::time_point start_;
};
class HostCompletion {
public:
    static std::shared_ptr<HostTicket> Append(const void* stream, std::function<void()> cancel = {});
    static std::shared_ptr<HostTicket> Snapshot(const void* stream);
    static bool AllowIpcBoundary(const void* stream) { return Snapshot(stream) == nullptr; }
    static rtError_t Record(const void* event, const void* stream);
    static rtError_t Depend(const void* stream, const void* event);
    static rtError_t QueryStream(const void* stream);
    static rtError_t QueryEvent(const void* event);
    static rtError_t CheckEventStatus(const void* event, rtEventStatus_t* status) {
        const auto error = QueryEvent(event);
        if (error == RT_ERROR_EVENT_NOT_COMPLETE) { *status = RT_EVENT_INIT; }
        return error;
    }
    static rtError_t WaitStream(const void* stream, int32_t timeout);
    static rtError_t WaitEvent(const void* event, int32_t timeout);
    static rtError_t MarkHostProducer(const void* stream);
    static bool HasHostProducer(const void* stream);
    static void ForgetStream(const void* stream);
    static void ForgetEvent(const void* event);
};
}
#endif
