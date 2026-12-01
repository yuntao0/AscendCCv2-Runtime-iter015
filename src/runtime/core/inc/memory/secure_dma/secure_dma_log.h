// Copyright (c) 2026 Huawei Technologies Co., Ltd.
#ifndef CCE_RUNTIME_SECURE_DMA_LOG_H
#define CCE_RUNTIME_SECURE_DMA_LOG_H
#include <cstddef>
#include <cstdint>
namespace secure_dma {
enum class LogLevel : std::uint32_t { kOff = 0U, kError = 1U, kInfo = 2U, kDetail = 3U, kTrace = 4U };
LogLevel CurrentLogLevel();
inline bool LogEnabled(LogLevel level) {
    return static_cast<std::uint32_t>(level) <= static_cast<std::uint32_t>(CurrentLogLevel());
}
// Snapshot identities while the caller owns them. Workers never dereference Stream/Context/Model for logs.
struct CopyLogContext {
    std::uint64_t serial = 0, bytes = 0, limit = 0, context = 0;
    std::uint64_t requestedThreshold = 0, nativeLimit = 0, plainSlice = 0, wireFrame = 0;
    std::uint32_t device = 0, direction = 0, streamFlags = 0;
    std::int32_t stream = -1, taskStream = -1, defaultStream = -1;
    std::int64_t model = -1;
    bool synchronous = false, captured = false;
};
void LogCopy(const CopyLogContext& copy, const char* event, const char* path, const char* decision,
             const char* reason, std::int32_t status, std::uint64_t ctrl = 0,
             std::uint64_t round = 0, std::int32_t replayStream = -1);
void LogKey(std::uint64_t serial, const char* side, std::uint32_t fingerprint, bool valid, const char* source);
void LogOperator(const char* variant, const char* symbol, bool sideLoaded);
void LogFailure(std::uint64_t serial, const char* stage, std::int32_t status, const char* detail);
// Synchronous launch scope only; nested launches restore their parent's identity on return/throw.
class TaskSubmitLogScope {
public:
    TaskSubmitLogScope(const CopyLogContext& copy, std::uint64_t ctrl);
    ~TaskSubmitLogScope();
    TaskSubmitLogScope(const TaskSubmitLogScope&) = delete;
    TaskSubmitLogScope& operator=(const TaskSubmitLogScope&) = delete;
    static bool Active();
    static void Record(const char* task, std::int32_t stream, std::int64_t id,
                       std::int64_t serial, std::int32_t status);
private:
    const CopyLogContext& copy_;
    std::uint64_t ctrl_;
    TaskSubmitLogScope* previous_;
    static thread_local TaskSubmitLogScope* current_;
};
// Use the allocated destination and TaskInfo, never the caller's pre-allocation stream guess.
// Snapshot before send: successful submission can make TaskInfo available for recycling.
// taskSn is the stable task identity. The raw id is only an allocation snapshot; DavidSendTask
// may rewrite it for a software SQ before constructing the actual SQE.
template<class Task, class Stream, class Send>
auto ObserveTaskSubmission(const char* kind, Task* task, Stream* stream, Send send, bool queued = true) -> decltype(send())
{
    if (!TaskSubmitLogScope::Active()) { return send(); }
    const auto streamId = stream->Id_();
    const std::int64_t taskId = queued ? static_cast<std::int64_t>(task->id) : -1;
    const std::int64_t taskSerial = queued ? static_cast<std::int64_t>(task->taskSn) : -1;
    const auto result = send();
    TaskSubmitLogScope::Record(kind, streamId, taskId, taskSerial, result);
    return result;
}
std::uint64_t NowMicros();
std::uint64_t NextSerial();
}
#endif
