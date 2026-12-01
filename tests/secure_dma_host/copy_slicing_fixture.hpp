#pragma once
// These fixtures only record lower-layer submissions; all loops and slice-size selection are production bodies.
#include "runtime/base.h"
#include "memory/secure_dma/secure_dma_transfer.h"
#include <algorithm>
#include <cassert>
#include <cinttypes>
#include <cstdint>
#include <new>
#include <memory>
#include <vector>
using char_t = char;
using rtMemcpyKind = rtMemcpyKind_t;
struct rtTaskCfgInfo_t {};
struct rtD2DAddrCfgInfo_t {};
struct rtMemcpyConfig_t {};
struct rtMemcpyCallbackParam {};
constexpr rtError_t RT_ERROR_CONTEXT_NULL = 20, RT_ERROR_STREAM_NULL = 21, RT_ERROR_STREAM_CONTEXT = 22;
constexpr int TS_FEATURE_D2D_ADDR_ASYNC = 1;
namespace cce {
namespace runtime {
class Context;
class Stream;
struct Submission {
    void* dst;
    const void* src;
    std::uint64_t bytes, maximum;
    Stream* stream;
    rtMemcpyKind_t kind;
    bool secure, synchronous;
};
struct Recorder {
    std::vector<Submission> copies;
    std::vector<Submission> largeCopies;
    bool enabled = true, uvm = false;
    std::uint64_t limit = 256ULL << 20U, realSizeCap = UINT64_MAX;
    std::size_t failAt = SIZE_MAX;
    unsigned mappings = 0, callbacks = 0;
    rtError_t Record(
        void* dst, const void* src, std::uint64_t bytes, std::uint64_t maximum, Stream* stream, rtMemcpyKind_t kind,
        bool secure, bool synchronous)
    {
        copies.push_back({dst, src, bytes, maximum, stream, kind, secure, synchronous});
        if (copies.size() == failAt) {
            return RT_ERROR_MEMORY_ALLOCATION;
        }
        return secure && bytes > limit ? RT_ERROR_FEATURE_NOT_SUPPORT : RT_ERROR_NONE;
    }
};
inline Recorder& Calls()
{
    static Recorder value;
    return value;
}
class Driver {
public:
    void* mapped = nullptr;
    rtError_t HostGetDevPointer(void*, unsigned, void** dst, bool)
    {
        ++Calls().mappings;
        *dst = mapped;
        return RT_ERROR_NONE;
    }
};
class Device {
public:
    Driver driver;
    Driver* Driver_() { return &driver; }
    unsigned Id_() const { return 0; }
    unsigned GetTschVersion() const { return 1; }
    bool CheckFeatureSupport(int) const { return true; }
};
class Stream {
public:
    Device* device = nullptr;
    Context* context = nullptr;
    bool capturing = false;
    Device* Device_() { return device; }
    Context* Context_() { return context; }
    bool IsCapturing() const { return capturing; }
    rtError_t Synchronize() { return RT_ERROR_NONE; }
};
class Context {
public:
    Stream* stream = nullptr;
    Stream* DefaultStream_() { return stream; }
};
inline Context*& Current()
{
    static Context* value = nullptr;
    return value;
}
inline Context* CurrentContext() { return Current(); }
class Runtime {
public:
    static Runtime* Instance()
    {
        static Runtime value;
        return &value;
    }
    bool ub = true;
    bool GetConnectUbFlag() const { return ub; }
};
#include "copy_slice_size.generated.inc"
static bool g_isAddrFlatDevice = false;
class UvmCallback {
public:
    static bool IsUvmMem(const void*, std::uint64_t) { return Calls().uvm; }
    template <class... Args>
    static void CreateMemcpyCallbackParam(Args...)
    {}
    static void MemcpyAsyncCallback(void*) {}
};
inline rtError_t LaunchHostFunc(Stream*, void (*)(void*), void* param)
{
    ++Calls().callbacks;
    delete static_cast<rtMemcpyCallbackParam*>(param);
    return RT_ERROR_NONE;
}
template <class T>
T RtPtrToUnConstPtr(const void* p)
{
    return static_cast<T>(const_cast<void*>(p));
}
inline rtError_t ConvertD2DCpyType(Stream*, std::uint32_t& trans, const void*, void*)
{
    trans = RT_MEMCPY_DIR_D2D_UB;
    return RT_ERROR_NONE;
}
inline rtError_t MemcopyAsync(
    void* dst, std::uint64_t max, const void* src, std::uint64_t bytes, rtMemcpyKind_t kind, Stream* stream,
    std::uint64_t* real, void*, const rtTaskCfgInfo_t*, const rtD2DAddrCfgInfo_t*)
{
    *real = std::min(bytes, Calls().realSizeCap);
    return Calls().Record(dst, src, bytes, max, stream, kind, false, false);
}
inline rtError_t Memcpy2DAsync(
    void*, std::uint64_t, const void*, std::uint64_t, std::uint64_t width, std::uint64_t height, rtMemcpyKind_t,
    std::uint64_t* real, Stream*, std::uint64_t)
{
    *real = width * height;
    return RT_ERROR_NONE;
}
class ApiImpl {
public:
    rtError_t MemcpyAsync(
        void*, std::uint64_t, const void*, std::uint64_t, rtMemcpyKind_t, Stream*, const rtTaskCfgInfo_t*,
        const rtD2DAddrCfgInfo_t*, bool, const rtMemcpyConfig_t*);
    rtError_t MemCopy2DAsync(
        void*, std::uint64_t, const void*, std::uint64_t, std::uint64_t, std::uint64_t, Stream*, rtMemcpyKind_t,
        rtMemcpyKind);
};
class ApiImplDavid : public ApiImpl {
public:
    rtError_t MemcpyAsync(
        void*, std::uint64_t, const void*, std::uint64_t, rtMemcpyKind_t, Stream*, const rtTaskCfgInfo_t*,
        const rtD2DAddrCfgInfo_t*, bool, const rtMemcpyConfig_t*);
    rtError_t MemCopy2DAsync(
        void*, std::uint64_t, const void*, std::uint64_t, std::uint64_t, std::uint64_t, Stream*, rtMemcpyKind_t,
        rtMemcpyKind);
};
} // namespace runtime
} // namespace cce
namespace secure_dma {
class Engine {
    SmallCopyLimits limits_;
public:
    Engine() {
        limits_.synchronous = limits_.asynchronous = cce::runtime::Calls().limit;
    }
    rtError_t CopySync(void*, const void*, std::uint64_t, Direction, cce::runtime::Stream*);
    rtError_t CheckSize(std::uint64_t, bool, std::uint64_t nativeMaximum = 0, CopyMode mode = CopyMode::kEager) const;
    rtError_t Copy(
        void* dst, const void* src, std::uint64_t bytes, Direction direction, cce::runtime::Stream* stream, void*,
        bool synchronous, std::uint64_t nativeMaximum, CopyMode mode = CopyMode::kEager)
    {
        const auto kind = direction == Direction::kH2D ? RT_MEMCPY_HOST_TO_DEVICE : RT_MEMCPY_DEVICE_TO_HOST;
        const auto sizeResult = CheckSize(bytes, synchronous, nativeMaximum, mode);
        if (sizeResult == RT_ERROR_FEATURE_NOT_SUPPORT) {
            auto& calls = cce::runtime::Calls();
            calls.largeCopies.push_back({dst, src, bytes, nativeMaximum, stream, kind, true, synchronous});
            return calls.largeCopies.size() == calls.failAt ? RT_ERROR_MEMORY_ALLOCATION : RT_ERROR_NONE;
        }
        if (sizeResult != RT_ERROR_NONE) { return sizeResult; }
        return cce::runtime::Calls().Record(dst, src, bytes, nativeMaximum, stream, kind, true, synchronous);
    }
};
inline rtError_t SubmitCopy(
    const std::shared_ptr<Engine>& engine, cce::runtime::Context*, cce::runtime::Stream* stream,
    void* dst, const void* src, std::uint64_t bytes, Direction direction, bool synchronous,
    std::uint64_t nativeMaximum, CopyMode mode)
{
    return engine->Copy(dst, src, bytes, direction, stream, nullptr, synchronous, nativeMaximum, mode);
}
class AsyncCopyRoute {
    std::shared_ptr<Engine> engine_;
    std::uint64_t nativeMaximum_ = 0;
    cce::runtime::Context* context_ = nullptr;
    cce::runtime::Stream* stream_ = nullptr;
    Direction direction_ = Direction::kH2D;
    CopyMode mode_ = CopyMode::kEager;
    void* originalDst_ = nullptr;
    const void* originalSrc_ = nullptr;
    std::uint64_t originalBytes_ = 0;
public:
    bool Prepare(
        cce::runtime::Context* context, cce::runtime::Stream* stream, void* dst, const void* src,
        std::uint64_t count, rtMemcpyKind_t kind, rtError_t& error)
    {
        if (!cce::runtime::Calls().enabled || kind == RT_MEMCPY_DEVICE_TO_DEVICE) { return false; }
        engine_ = std::make_shared<Engine>();
        context_ = context;
        stream_ = stream;
        mode_ = stream && stream->IsCapturing() ? CopyMode::kCapture : CopyMode::kEager;
        direction_ = kind == RT_MEMCPY_HOST_TO_DEVICE ? Direction::kH2D : Direction::kD2H;
        originalDst_ = dst;
        originalSrc_ = src;
        originalBytes_ = count;
        error = cce::runtime::Calls().uvm ? RT_ERROR_FEATURE_NOT_SUPPORT : RT_ERROR_NONE;
        return true;
    }
    bool TryLargeCopy(std::uint64_t nativeMaximum, rtError_t& result);
    rtError_t Submit(void* dst, const void* src, std::uint64_t count);
};
inline bool TryPrepare2dAsync(
    cce::runtime::Context*, void*, std::uint64_t dp, const void*, std::uint64_t sp, std::uint64_t width,
    std::uint64_t height, rtMemcpyKind_t, rtError_t& error)
{
    error = height && width > UINT64_MAX / height ?
                RT_ERROR_INVALID_VALUE :
                (dp != width || sp != width ? RT_ERROR_FEATURE_NOT_SUPPORT : RT_ERROR_NONE);
    return cce::runtime::Calls().enabled;
}
} // namespace secure_dma
#define RT_LOG(...) ((void)0)
#define UNUSED(x) ((void)(x))
#define unlikely(x) (x)
#define CHECK_CONTEXT_VALID_WITH_RETURN(c, e) \
    do {                                      \
        if (!(c))                             \
            return (e);                       \
    } while (false)
#define NULL_PTR_RETURN_MSG(p, e) \
    do {                          \
        if (!(p))                 \
            return (e);           \
    } while (false)
#define NULL_PTR_RETURN_MSG_OUTER_WITH_FUNC_DESC(p, e, ...) NULL_PTR_RETURN_MSG(p, e)
#define NULL_STREAM_PTR_RETURN_MSG(p) NULL_PTR_RETURN_MSG(p, RT_ERROR_STREAM_NULL)
#define COND_RETURN_AND_MSG_INVALID_CONTEXT_STREAM(s, c, e) \
    do {                                                    \
        if ((s)->Context_() != (c))                         \
            return (e);                                     \
    } while (false)
#define COND_RETURN_AND_MSG_OUTER(c, e, ...) \
    do {                                     \
        if (c)                               \
            return (e);                      \
    } while (false)
#define COND_RETURN_WITH_NOLOG(c, e) COND_RETURN_AND_MSG_OUTER(c, e)
#define ERROR_RETURN_MSG_INNER(e, ...) \
    do {                               \
        if ((e) != RT_ERROR_NONE)      \
            return (e);                \
    } while (false)
#define ERROR_PROC_RETURN_MSG_INNER(e, action, ...) \
    do {                                            \
        if ((e) != RT_ERROR_NONE) {                 \
            action;                                 \
            return (e);                             \
        }                                           \
    } while (false)
