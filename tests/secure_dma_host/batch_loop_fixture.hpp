#pragma once
#include <cstddef>
#include <cstdint>
#include <vector>
using rtError_t = std::int32_t;
constexpr rtError_t RT_ERROR_NONE = 0;
constexpr rtError_t RT_ERROR_CONTEXT_NULL = 1;
constexpr rtError_t RT_ERROR_STREAM_NULL = 2;
constexpr rtError_t RT_ERROR_DRV_NOT_SUPPORT = 3;
constexpr rtError_t RT_ERROR_INVALID_VALUE = 4;
enum rtMemcpyKind_t { RT_MEMCPY_HOST_TO_DEVICE };
enum rtMemLocationType { RT_MEMORY_LOC_DEVICE, RT_MEMORY_LOC_UNREGISTERED };
struct rtPtrAttributes_t { struct { rtMemLocationType type; } location; };
struct rtMemcpyBatchAttr {};
constexpr int RT_LOG_DEBUG = 0;
template<class... Args> void BatchLoopLog(int, const char*, Args...) {}
#define RT_LOG(level, ...) BatchLoopLog(level, __VA_ARGS__)
#define CHECK_CONTEXT_VALID_WITH_PROC_RETURN(context, error, proc) \
    if (!ContextManage::CheckContextIsValid(context, true)) { proc; return (error); } \
    const ContextProtect context##Cp(context)
#define NULL_STREAM_PTR_RETURN_MSG(stream) do { if (!(stream)) return RT_ERROR_STREAM_NULL; } while (false)
#define ERROR_RETURN_MSG_INNER(error, ...) do { if ((error) != RT_ERROR_NONE) return (error); } while (false)
#define COND_RETURN_AND_MSG_INNER(condition, error, ...) do { if (condition) return (error); } while (false)

namespace cce { namespace runtime {
class Stream { public: int Id_() const { return 7; } };
class Context {
public:
    explicit Context(Stream* stream) : stream_(stream) {}
    Stream* DefaultStream_() const { return stream_; }
    bool valid = true;
    unsigned protectedUses = 0;
private:
    Stream* stream_;
};
class ContextManage {
public:
    static bool CheckContextIsValid(Context* context, bool) { return context && context->valid; }
};
class ContextProtect {
public:
    explicit ContextProtect(Context* context) : context_(context) { ++context_->protectedUses; }
    ~ContextProtect() { --context_->protectedUses; }
private:
    Context* context_;
};
inline Context*& ActiveContext() { static Context* value = nullptr; return value; }
inline Context* CurrentContext() { return ActiveContext(); }
inline void SetFailIndex(std::size_t* target, std::size_t index) { if (target) *target = index; }
inline rtError_t& StreamResult() { static rtError_t value = RT_ERROR_NONE; return value; }
inline unsigned& StreamCalls() { static unsigned value = 0; return value; }
inline bool& SawContextProtection() { static bool value = false; return value; }
inline rtError_t StreamSynchronize(Stream*, int) {
    ++StreamCalls();
    SawContextProtection() = ActiveContext() && ActiveContext()->protectedUses != 0;
    return StreamResult();
}
class ApiImpl {
public:
    bool pageable = false;
    rtError_t validationResult = RT_ERROR_NONE;
    std::vector<rtError_t> asyncResults;
    std::vector<rtError_t> syncResults;
    unsigned asyncCalls = 0;
    unsigned syncCalls = 0;
    rtError_t ValidateAndCheckMemCpyBatchAsync(void*, std::size_t, void*, std::size_t,
        const rtMemcpyBatchAttr&, rtPtrAttributes_t& dst, rtPtrAttributes_t& src, rtMemcpyKind_t& kind) {
        dst.location.type = RT_MEMORY_LOC_DEVICE;
        src.location.type = pageable ? RT_MEMORY_LOC_UNREGISTERED : RT_MEMORY_LOC_DEVICE;
        kind = RT_MEMCPY_HOST_TO_DEVICE;
        return validationResult;
    }
    rtError_t MemCopySync(void*, std::size_t, const void*, std::size_t, rtMemcpyKind_t) {
        const auto index = syncCalls++;
        return index < syncResults.size() ? syncResults[index] : RT_ERROR_NONE;
    }
    rtError_t MemcpyAsync(void*, std::size_t, const void*, std::size_t, rtMemcpyKind_t,
        Stream*, const void*, const void*, bool, const void*) {
        const auto index = asyncCalls++;
        return index < asyncResults.size() ? asyncResults[index] : RT_ERROR_NONE;
    }
    rtError_t LoopMemcpyAsync(void** const, const std::size_t* const, void** const, const std::size_t* const,
        std::size_t, const rtMemcpyBatchAttr* const, const std::size_t* const, std::size_t,
        std::size_t* const, Stream* const);
};
}} // namespace cce::runtime
