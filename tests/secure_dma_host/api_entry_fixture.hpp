#pragma once
// Only the Runtime dependencies around the extracted, unchanged ApiImpl bodies are fake.
#include "api.hpp"
#include "context.hpp"
#include "device.hpp"
#include "drv/driver.hpp"
#include "runtime.hpp"
#include "stream.hpp"
#include "memory/secure_dma/secure_dma_route.h"
#include <cinttypes>
#include <cstdint>
#include <new>

using rtMemcpyKind = rtMemcpyKind_t;
struct rtMemcpyBatchAttr {};
namespace cce { namespace runtime {
inline Context*& ApiEntryCurrentContext() { static Context* value = nullptr; return value; }
inline Context* CurrentContext() { return ApiEntryCurrentContext(); }
inline void SetFailIndex(std::size_t* target, std::size_t index) { if (target) { *target = index; } }
inline rtError_t StreamSynchronize(Stream* stream, int) { return stream->Synchronize(); }

// Macro expansion and ancillary host-task type mirror the existing API call boundary.
class HostTaskMemCpy {
public:
    HostTaskMemCpy(Device* device, void* dst, std::uint64_t max, const void* src,
                   std::uint64_t count, rtMemcpyKind_t kind)
        : device_(device), dst_(dst), max_(max), src_(src), count_(count), kind_(kind) {}
    rtError_t AsyncCall() { return device_->Driver_()->MemCopySync(dst_, max_, src_, count_, kind_); }
private:
    Device* device_;
    void* dst_;
    std::uint64_t max_;
    const void* src_;
    std::uint64_t count_;
    rtMemcpyKind_t kind_;
};
class ApiImpl {
public:
    rtError_t MemCopySync(void*, std::uint64_t, const void*, std::uint64_t, rtMemcpyKind_t, std::uint32_t = 0);
    rtError_t MemCopySyncEx(void*, std::uint64_t, const void*, std::uint64_t, rtMemcpyKind_t);
    rtError_t MemCopy2DSync(void*, std::uint64_t, const void*, std::uint64_t, std::uint64_t,
                            std::uint64_t, rtMemcpyKind_t, rtMemcpyKind);
    rtError_t MemcpyHostTask(void*, std::uint64_t, const void*, std::uint64_t, rtMemcpyKind_t, Stream*);
    rtError_t LoopMemcpyAsync(void** const, const std::size_t* const, void** const, const std::size_t* const,
        std::size_t, const rtMemcpyBatchAttr* const, const std::size_t* const, std::size_t,
        std::size_t* const, Stream* const);
    rtError_t ValidateAndCheckMemCpyBatchAsync(void* dst, std::size_t maximum, void* src, std::size_t bytes,
        const rtMemcpyBatchAttr&, rtPtrAttributes_t& dstAttr, rtPtrAttributes_t& srcAttr, rtMemcpyKind_t& kind) {
        if (bytes > maximum) { return RT_ERROR_INVALID_VALUE; }
        auto* driver = CurrentContext()->Device_()->Driver_();
        auto result = driver->PtrGetAttributes(dst, &dstAttr);
        if (result == RT_ERROR_NONE) { result = driver->PtrGetAttributes(src, &srcAttr); }
        kind = srcAttr.location.type == RT_MEMORY_LOC_DEVICE ? RT_MEMCPY_DEVICE_TO_HOST : RT_MEMCPY_HOST_TO_DEVICE;
        return result;
    }
    // The separate copy_slicing target tests the full native async bodies. Here only their
    // forwarding boundary is fake, so the real batch loop executes the production secure route.
    rtError_t MemcpyAsync(void* dst, std::size_t, const void* src, std::size_t bytes, rtMemcpyKind_t kind,
        Stream* stream, const void*, const void*, bool, const void*) {
        secure_dma::AsyncCopyRoute route;
        rtError_t result = RT_ERROR_NONE;
        if (!route.Prepare(CurrentContext(), stream, dst, src, bytes, kind, result)) { return RT_ERROR_INVALID_VALUE; }
        if (result == RT_ERROR_NONE && !route.TryLargeCopy(CalculateMemcpyAsyncSingleMaxSize(kind), result)) {
            result = route.Submit(dst, src, bytes);
        }
        return result;
    }
};
}} // namespace cce::runtime

constexpr rtError_t RT_ERROR_CONTEXT_NULL = RT_ERROR_INVALID_VALUE;
constexpr rtError_t RT_ERROR_DEVICE_TASK_ABORT = 10;
constexpr std::uint32_t WITHOUT_CHECK_KIND = 1;
constexpr std::uint32_t NOT_CHECK_KIND_BUT_CHECK_PINNED = 2;
constexpr std::uint32_t RT_STREAM_FORBIDDEN_DEFAULT = 1;
constexpr std::uint32_t RT_HOST_TASK_TYPE_MEMCPY = 1;
constexpr std::uint32_t DEVMM_MEMCPY2D_SYNC = 1;
enum class RtOptionalFeatureType { RT_FEATURE_MEM_MBUF_COPY };
namespace ErrorCode { constexpr int EE1013 = 1; }
#define RT_LOG_DEBUG 0
#define RT_LOG_INFO 0
#define RT_LOG(...) ((void)0)
#define CHECK_CONTEXT_VALID_WITH_RETURN(context, error) do { if (!(context)) return (error); } while (false)
#define NULL_PTR_RETURN_MSG_OUTER_WITH_FUNC_DESC(ptr, error, desc) do { if (!(ptr)) return (error); } while (false)
#define CHECK_CAPTURE_MODE_SUPPORT_AND_RETURN_WITH_DESC(context, desc) ((void)0)
#define COND_PROC(condition, action) do { if (condition) { action; } } while (false)
#define IS_SUPPORT_CHIP_FEATURE(chip, feature) ((void)(chip), false)
#define TIMESTAMP_BEGIN(name) ((void)0)
#define TIMESTAMP_END(name) ((void)0)
#define NULL_STREAM_PTR_RETURN_MSG(stream) do { if (!(stream)) return RT_ERROR_INVALID_VALUE; } while (false)
#define COND_RETURN_AND_MSG_OUTER(condition, error, ...) do { if (condition) return (error); } while (false)
#define DELETE_O(ptr) do { delete (ptr); (ptr) = nullptr; } while (false)
#define ERROR_RETURN(error, ...) return (error)
#define CHECK_CONTEXT_VALID_WITH_PROC_RETURN(context, error, proc) \
    do { if (!(context)) { proc; return (error); } } while (false)
#define ERROR_RETURN_MSG_INNER(error, ...) do { if ((error) != RT_ERROR_NONE) { return (error); } } while (false)
#define COND_RETURN_AND_MSG_INNER(condition, error, ...) do { if (condition) { return (error); } } while (false)
