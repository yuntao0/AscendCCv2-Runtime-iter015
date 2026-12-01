/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#include "memory/secure_dma/secure_dma_log.h"
#include "memory/secure_dma/secure_dma_protocol.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <unistd.h>

/*
 * Implementation of the host side log. See secure_dma_log.h for what each record is for.
 *
 * DESTINATION. Records go to stderr, not to the runtime's own log. That is a deliberate choice for the
 * bring up phase: the acceptance scripts capture stderr directly, the records survive a run that ends in a
 * device abort, and nothing has to be configured on the target for them to appear. It also keeps this TU
 * free of the runtime log header, so that lean TUs can call in here without dragging that include closure
 * behind them -- which is the failure this file's header comment warns about.
 */
namespace secure_dma {
namespace {
constexpr const char *kPrefix = "[SECDMA]";

LogLevel ParseLevel()
{
    const char *raw = std::getenv("ASCEND_SECURE_DMA_LOG");
    if (raw == nullptr) {
        return LogLevel::kError;
    }
    if (std::strcmp(raw, "off") == 0) { return LogLevel::kOff; }
    if (std::strcmp(raw, "error") == 0) { return LogLevel::kError; }
    if (std::strcmp(raw, "info") == 0) { return LogLevel::kInfo; }
    if (std::strcmp(raw, "detail") == 0) { return LogLevel::kDetail; }
    if (std::strcmp(raw, "trace") == 0) { return LogLevel::kTrace; }
    /*
     * An unrecognised value is a typo in a test script, and silently falling back to the default would hide
     * it for the length of a campaign. Say so once and take the most verbose reading, because somebody who
     * set the variable at all wanted more output rather than less.
     */
    (void)std::fprintf(stderr, "%s level=? unrecognised ASCEND_SECURE_DMA_LOG=\"%s\", using trace\n",
                       kPrefix, raw);
    return LogLevel::kTrace;
}

void Emit(const LogLevel level, const char *body)
{
    if (!LogEnabled(level)) {
        return;
    }
    (void)std::fprintf(stderr, "%s %s\n", kPrefix, body);
    (void)std::fflush(stderr);
}
}  // namespace

LogLevel CurrentLogLevel()
{
    /*
     * Read the environment once. A per call getenv would be a syscall-shaped cost on a path that logs per
     * request, and the level is not meant to change inside a process.
     */
    static const LogLevel level = ParseLevel();
    return level;
}

std::uint64_t NowMicros()
{
    const auto now = std::chrono::steady_clock::now().time_since_epoch();
    return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(now).count());
}

std::uint64_t NextSerial()
{
    static std::atomic<std::uint64_t> counter{0U};
    return counter.fetch_add(1U, std::memory_order_relaxed) + 1U;
}

void LogCopy(const CopyLogContext& copy, const char* event, const char* path, const char* decision,
             const char* reason, std::int32_t status, std::uint64_t ctrl,
             std::uint64_t round, std::int32_t replayStream)
{
    const auto level = status == 0 ? LogLevel::kInfo : LogLevel::kError;
    if (!LogEnabled(level)) { return; }
    const char* direction = copy.direction == static_cast<std::uint32_t>(Direction::kH2D) ? "H2D" :
        (copy.direction == static_cast<std::uint32_t>(Direction::kD2H) ? "D2H" : "unknown");
    const char* transport = ((std::strcmp(path, "small-graph") == 0 || std::strcmp(path, "small-eager") == 0) ||
                             std::strcmp(path, "large-pipeline") == 0) ? "driver-sync" : "none";
    // An activation can be refused before its first accepted round; it is still a replay attempt.
    const bool replay = round != 0 || std::strcmp(event, "RUN") == 0;
    char body[1024];
    (void)std::snprintf(body, sizeof(body),
        "%s pid=%ld xfer=%llu path=%s decision=%s call=%s mode=%s direction=%s bytes=%llu "
        "requested_threshold=%llu limit=%llu native_limit=%llu plain_slice=%llu wire_frame=%llu "
        "device=%u context=0x%llx stream=%d task_stream_snapshot=%d default_stream=%s stream_flags=0x%x "
        "model=%lld ctrl=0x%llx round=%llu replay_stream=%d transport=%s status=%d reason=%s",
        event, static_cast<long>(getpid()), static_cast<unsigned long long>(copy.serial), path, decision,
        copy.synchronous ? "sync" : "async", copy.captured ? (replay ? "replay" : "capture") : "eager", direction,
        static_cast<unsigned long long>(copy.bytes), static_cast<unsigned long long>(copy.requestedThreshold),
        static_cast<unsigned long long>(copy.limit), static_cast<unsigned long long>(copy.nativeLimit),
        static_cast<unsigned long long>(copy.plainSlice), static_cast<unsigned long long>(copy.wireFrame), copy.device,
        static_cast<unsigned long long>(copy.context), copy.stream, copy.taskStream,
        copy.defaultStream < 0 ? "unknown" : (copy.defaultStream ? "yes" : "no"), copy.streamFlags,
        static_cast<long long>(copy.model), static_cast<unsigned long long>(ctrl),
        static_cast<unsigned long long>(round), replayStream, transport, status, reason);
    Emit(level, body);
}

thread_local TaskSubmitLogScope* TaskSubmitLogScope::current_ = nullptr;
TaskSubmitLogScope::TaskSubmitLogScope(const CopyLogContext& copy, std::uint64_t ctrl)
    : copy_(copy), ctrl_(ctrl), previous_(current_)
{ current_ = this; }
TaskSubmitLogScope::~TaskSubmitLogScope() { current_ = previous_; }
bool TaskSubmitLogScope::Active() { return current_ != nullptr; }
void TaskSubmitLogScope::Record(const char* task, std::int32_t stream, std::int64_t id,
                                std::int64_t serial, std::int32_t status)
{
    const auto level = status == 0 ? LogLevel::kInfo : LogLevel::kError;
    if (!current_ || !LogEnabled(level)) { return; }
    const auto& copy = current_->copy_;
    char body[512];
    (void)std::snprintf(body, sizeof(body),
        "TASK pid=%ld xfer=%llu device=%u context=0x%llx ctrl=0x%llx mode=%s task=%s "
        "task_stream=%d task_id_snapshot=%lld task_sn=%lld decision=%s status=%d",
        static_cast<long>(getpid()), static_cast<unsigned long long>(copy.serial), copy.device,
        static_cast<unsigned long long>(copy.context), static_cast<unsigned long long>(current_->ctrl_),
        copy.captured ? "capture" : "eager", task, stream, static_cast<long long>(id), static_cast<long long>(serial),
        status == 0 ? "accepted" : "refuse", status);
    Emit(level, body);
}

void LogKey(const std::uint64_t serial, const char *side, const std::uint32_t fingerprint, const bool valid,
            const char *source)
{
    const auto level = valid ? LogLevel::kInfo : LogLevel::kError;
    if (!LogEnabled(level)) { return; }
    char body[256];
    (void)std::snprintf(body, sizeof(body), "KEY    xfer=%llu side=%s fingerprint=0x%08x valid=%s source=%s",
                        static_cast<unsigned long long>(serial), side, fingerprint, valid ? "yes" : "NO",
                        source);
    Emit(level, body);
}

void LogFailure(const std::uint64_t serial, const char *stage, const std::int32_t status, const char *detail)
{
    if (!LogEnabled(LogLevel::kError)) { return; }
    char body[320];
    (void)std::snprintf(body, sizeof(body), "FAIL   xfer=%llu stage=%s status=%d detail=%s",
                        static_cast<unsigned long long>(serial), stage, status, detail);
    Emit(LogLevel::kError, body);
}

void LogOperator(const char* variant, const char* symbol, bool sideLoaded)
{
    if (!LogEnabled(LogLevel::kInfo)) { return; }
    char body[256];
    (void)std::snprintf(body, sizeof(body), "OPERATOR pid=%ld operator=%s symbol=%s deployment=%s",
                       static_cast<long>(getpid()), variant, symbol, sideLoaded ? "side-loaded" : "builtin");
    Emit(LogLevel::kInfo, body);
}

}  // namespace secure_dma
