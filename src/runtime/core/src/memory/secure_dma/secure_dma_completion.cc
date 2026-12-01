// Copyright (c) 2026 Huawei Technologies Co., Ltd.
#include "memory/secure_dma/secure_dma_completion.h"
#include <chrono>
#include <algorithm>
#include <map>
#include <set>
#include <vector>
namespace secure_dma {
namespace {
std::mutex registryMutex;
std::set<const void*> producers;
std::map<const void*, std::shared_ptr<HostTicket>> streams;
struct EventFrontier {
    std::shared_ptr<HostTicket> ticket;
    bool hostProducer = false;
};
// Provenance belongs to the record generation, including records without a secure transfer ticket.
std::map<const void*, EventFrontier> events;
rtError_t Query(const std::shared_ptr<HostTicket>& ticket) { return ticket ? ticket->Query() : RT_ERROR_NONE; }
rtError_t Wait(const std::shared_ptr<HostTicket>& ticket, int32_t timeout) {
    try {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout < 0 ? 0 : timeout);
        std::vector<const HostTicket*> pending, visited;
        if (ticket) { pending.push_back(ticket.get()); }
        while (!pending.empty()) {
            const auto* current = pending.back(); pending.pop_back();
            if (current->aggregateDone.load(std::memory_order_acquire) ||
                std::find(visited.begin(), visited.end(), current) != visited.end()) { continue; }
            visited.push_back(current);
            std::unique_lock<std::mutex> lock(current->mutex);
            auto ready = [&] { return current->result.load(std::memory_order_acquire) != RT_ERROR_STREAM_NOT_COMPLETE; };
            if (timeout < 0) { current->changed.wait(lock, ready); }
            else if (!current->changed.wait_until(lock, deadline, ready)) { return RT_ERROR_STREAM_SYNC_TIMEOUT; }
            const auto error = current->result.load(std::memory_order_acquire);
            if (error != RT_ERROR_NONE) { return error; }
            if (current->previous) { pending.push_back(current->previous.get()); }
            if (current->dependency && current->dependency != current->previous) { pending.push_back(current->dependency.get()); }
        }
        for (const auto* current : visited) { current->aggregateDone.store(true, std::memory_order_release); }
        return RT_ERROR_NONE;
    } catch (...) { return RT_ERROR_MEMORY_ALLOCATION; }
}
EventFrontier EventSnapshot(const void* event) {
    const std::lock_guard<std::mutex> lock(registryMutex);
    auto it = events.find(event); return it == events.end() ? EventFrontier{} : it->second;
}
}
rtError_t HostTicket::Query() const { return QueryState(false); }
rtError_t HostTicket::QueryHostAccess() const { return QueryState(true); }
rtError_t HostTicket::QueryState(bool hostAccessOnly) const {
    const auto local = result.load(std::memory_order_acquire);
    if (local != RT_ERROR_NONE && (!hostAccessOnly || local != RT_ERROR_STREAM_NOT_COMPLETE)) { return local; }
    if (hostAccessOnly) {
        const auto ready = hostAccess.load(std::memory_order_acquire);
        if (ready != RT_ERROR_NONE) { return ready; }
    }
    if (aggregateDone.load(std::memory_order_acquire)) { return RT_ERROR_NONE; }
    try {
        // Reuse capacity across hot polls; first use/growth is caught and converted at this C API boundary.
        // Immutable links and monotonic terminal results allow memoizing successfully checked subgraphs.
        thread_local std::vector<const HostTicket*> pending, visited;
        pending.clear(); visited.clear(); pending.push_back(this);
        while (!pending.empty()) {
            const auto* current = pending.back(); pending.pop_back();
            if (current->aggregateDone.load(std::memory_order_acquire) ||
                std::find(visited.begin(), visited.end(), current) != visited.end()) { continue; }
            visited.push_back(current);
            const auto error = current->result.load(std::memory_order_acquire);
            if (error != RT_ERROR_NONE && (!hostAccessOnly || error != RT_ERROR_STREAM_NOT_COMPLETE)) { return error; }
            if (hostAccessOnly) {
                const auto ready = current->hostAccess.load(std::memory_order_acquire);
                if (ready != RT_ERROR_NONE) { return ready; }
            }
            if (current->previous) { pending.push_back(current->previous.get()); }
            if (current->dependency && current->dependency != current->previous) { pending.push_back(current->dependency.get()); }
        }
        // Host readiness is not public success: a later Device failure must remain observable.
        if (!hostAccessOnly) {
            for (const auto* current : visited) { current->aggregateDone.store(true, std::memory_order_release); }
        }
        return RT_ERROR_NONE;
    } catch (...) { return RT_ERROR_MEMORY_ALLOCATION; }
}
std::shared_ptr<HostTicket> HostCompletion::Append(const void* stream, std::function<void()> cancel) {
    const std::lock_guard<std::mutex> lock(registryMutex);
    auto& prefix = streams[stream];
    if (Query(prefix) == RT_ERROR_NONE) { prefix.reset(); }
    auto next = std::make_shared<HostTicket>(prefix); next->cancel = std::move(cancel);
    prefix = std::move(next); return prefix;
}
std::shared_ptr<HostTicket> HostCompletion::Snapshot(const void* stream) {
    const std::lock_guard<std::mutex> lock(registryMutex);
    auto it = streams.find(stream); return it == streams.end() ? nullptr : it->second;
}
rtError_t HostCompletion::Record(const void* event, const void* stream) {
    try {
    const std::lock_guard<std::mutex> lock(registryMutex);
    auto it = streams.find(stream);
    events[event] = EventFrontier{it == streams.end() ? nullptr : it->second, producers.count(stream) != 0};
    return RT_ERROR_NONE;
    } catch (...) { return RT_ERROR_MEMORY_ALLOCATION; }
}
rtError_t HostCompletion::Depend(const void* stream, const void* event) {
    try {
        const std::lock_guard<std::mutex> lock(registryMutex);
        auto recorded = events.find(event);
        if (recorded == events.end()) { return RT_ERROR_NONE; }
        // Propagate before ticket pruning: a callback/IPC producer can have no pending secure ticket.
        // Re-record replaces this snapshot, never an already propagated stream marker.
        if (recorded->second.hostProducer) { producers.insert(stream); }
        auto current = streams.find(stream);
        auto previous = current == streams.end() ? nullptr : current->second;
        auto dependency = recorded->second.ticket;
        if (Query(previous) == RT_ERROR_NONE) { previous.reset(); }
        if (Query(dependency) == RT_ERROR_NONE) { dependency.reset(); }
        if (!dependency || dependency == previous) {
            // A completed wait is a no-op. Retire the stream's proven-success prefix now, without
            // waiting for another Host completion Append. Events and callers retain their own snapshot owners.
            if (current != streams.end()) {
                if (previous) { current->second = std::move(previous); }
                else { streams.erase(current); }
            }
            return RT_ERROR_NONE;
        }
        auto joined = std::make_shared<HostTicket>(std::move(previous));
        // Keep a foreign dependency on its own edge: tearing down this stream must not cancel its producer.
        joined->dependency = std::move(dependency);
        joined->Finish(RT_ERROR_NONE);
        streams[stream] = std::move(joined);
        return RT_ERROR_NONE;
    } catch (...) { return RT_ERROR_MEMORY_ALLOCATION; }
}
rtError_t HostCompletion::QueryStream(const void* stream) { return Query(Snapshot(stream)); }
rtError_t HostCompletion::QueryEvent(const void* event) {
    auto error = Query(EventSnapshot(event).ticket);
    return error == RT_ERROR_STREAM_NOT_COMPLETE ? RT_ERROR_EVENT_NOT_COMPLETE : error;
}
rtError_t HostCompletion::WaitStream(const void* stream, int32_t timeout) { return Wait(Snapshot(stream), timeout); }
rtError_t HostCompletion::WaitEvent(const void* event, int32_t timeout) {
    auto error = Wait(EventSnapshot(event).ticket, timeout);
    return error == RT_ERROR_STREAM_SYNC_TIMEOUT ? RT_ERROR_EVENT_SYNC_TIMEOUT : error;
}
rtError_t HostCompletion::MarkHostProducer(const void* stream) {
    try {
        const std::lock_guard<std::mutex> lock(registryMutex); producers.insert(stream);
        return RT_ERROR_NONE;
    } catch (...) { return RT_ERROR_MEMORY_ALLOCATION; }
}
bool HostCompletion::HasHostProducer(const void* stream) {
    const std::lock_guard<std::mutex> lock(registryMutex); return producers.count(stream) != 0;
}
void HostCompletion::ForgetStream(const void* stream) {
    std::shared_ptr<HostTicket> prefix;
    { const std::lock_guard<std::mutex> lock(registryMutex);
      producers.erase(stream);
      auto it = streams.find(stream); if (it == streams.end()) { return; }
      prefix = std::move(it->second); streams.erase(it); }
    for (auto p = prefix; p; p = p->previous) { if (p->result.load(std::memory_order_acquire) == RT_ERROR_STREAM_NOT_COMPLETE && p->cancel) { p->cancel(); } }
}
void HostCompletion::ForgetEvent(const void* event) {
    const std::lock_guard<std::mutex> lock(registryMutex); events.erase(event);
}
}
