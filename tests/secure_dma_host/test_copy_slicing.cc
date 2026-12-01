#include "copy_slicing_fixture.hpp"
#include "copy_slicing.generated.inc"
#include <sys/mman.h>
using namespace cce::runtime;
constexpr std::uint64_t kUnit = 256ULL << 20U;
constexpr std::uint64_t kLength = 2U * kUnit + 37;
static void Check(
    void* dst, const void* src, Stream* stream, std::uint64_t step, bool synchronous, bool secure,
    std::uint64_t length = kLength)
{
    std::uint64_t done = 0;
    for (const auto& copy : Calls().copies) {
        assert(copy.dst == static_cast<char*>(dst) + done && copy.src == static_cast<const char*>(src) + done);
        assert(copy.bytes == std::min(step, length - done));
        assert(copy.stream == stream && copy.secure == secure && copy.synchronous == synchronous);
        done += std::min(copy.bytes, secure ? UINT64_MAX : Calls().realSizeCap);
    }
    assert(done == length);
}
template <class Api>
void AsyncCases(Api& api, Device& device, Context& context, Stream& explicitStream, void* dst, void* src)
{
    for (bool ub : {false, true}) {
        Runtime::Instance()->ub = ub;
        const auto step = ub ? kUnit : (64ULL << 20U);
        for (bool secure : {false, true}) {
            for (auto kind : {RT_MEMCPY_HOST_TO_DEVICE, RT_MEMCPY_DEVICE_TO_HOST}) {
                for (bool capture : {false, true}) {
                    for (Stream* requested : {static_cast<Stream*>(nullptr), &explicitStream}) {
                        Calls() = Recorder{};
                        Calls().enabled = secure;
                        auto* actual = requested ? requested : context.stream;
                        actual->capturing = capture;
                        assert(
                            api.MemcpyAsync(
                                dst, kLength, src, kLength, kind, requested, nullptr, nullptr, false, nullptr) == 0);
                        if (secure) {
                            assert(Calls().copies.empty() && Calls().largeCopies.size() == 1U);
                            const auto& copy = Calls().largeCopies.front();
                            assert(copy.dst == dst && copy.src == src && copy.bytes == kLength);
                            assert(copy.stream == actual && copy.kind == kind && copy.maximum == step);
                        } else {
                            Check(dst, src, actual, step, false, false);
                            for (const auto& copy : Calls().copies) { assert(copy.kind == kind); }
                        }
                        actual->capturing = false;
                    }
                }
            }
        }
    }
    Runtime::Instance()->ub = true;
    Calls() = Recorder{};
    Calls().failAt = 1;
    assert(
        api.MemcpyAsync(
            dst, kLength, src, kLength, RT_MEMCPY_HOST_TO_DEVICE, nullptr, nullptr, nullptr, false, nullptr) ==
        RT_ERROR_MEMORY_ALLOCATION);
    assert(Calls().copies.empty() && Calls().largeCopies.size() == 1U);
    Calls() = Recorder{};
    Calls().limit = 16ULL << 20U;
    // The production API must hand off the original request once, before its native loop.
    assert(
        api.MemcpyAsync(
            dst, kLength, src, kLength, RT_MEMCPY_HOST_TO_DEVICE, nullptr, nullptr, nullptr, false, nullptr) ==
        RT_ERROR_NONE);
    assert(Calls().copies.empty() && Calls().largeCopies.size() == 1);
    const auto& large = Calls().largeCopies.front();
    assert(large.bytes == kLength && large.dst == dst && large.src == src && large.stream == context.stream);
    Calls() = Recorder{};
    Calls().limit = 16ULL << 20U;
    context.stream->capturing = true;
    assert(api.MemcpyAsync(dst, kLength, src, kLength, RT_MEMCPY_HOST_TO_DEVICE,
        nullptr, nullptr, nullptr, false, nullptr) == RT_ERROR_NONE);
    assert(Calls().copies.empty() && Calls().largeCopies.size() == 1U);
    context.stream->capturing = false;
    Calls() = Recorder{};
    Calls().enabled = false;
    Calls().realSizeCap = 128ULL << 20U;
    assert(
        api.MemcpyAsync(
            dst, kLength, src, kLength, RT_MEMCPY_HOST_TO_DEVICE, nullptr, nullptr, nullptr, false, nullptr) == 0);
    Check(dst, src, context.stream, kUnit, false, false);
    for (const auto& copy : Calls().copies) {
        assert(copy.maximum == kLength - (static_cast<char*>(copy.dst) - static_cast<char*>(dst)));
    }
    Calls() = Recorder{};
    Calls().enabled = false;
    Calls().failAt = 2U;
    assert(api.MemcpyAsync(dst, kLength, src, kLength, RT_MEMCPY_HOST_TO_DEVICE, nullptr,
        nullptr, nullptr, false, nullptr) == RT_ERROR_MEMORY_ALLOCATION);
    assert(Calls().copies.size() == 2U && Calls().largeCopies.empty());
    assert(!Calls().copies[0].secure && !Calls().copies[1].secure);
    Calls() = Recorder{};
    Calls().uvm = true;
    assert(
        api.MemcpyAsync(
            dst, kLength, src, kLength, RT_MEMCPY_HOST_TO_DEVICE, nullptr, nullptr, nullptr, false, nullptr) ==
        RT_ERROR_FEATURE_NOT_SUPPORT);
    assert(Calls().copies.empty() && Calls().callbacks == 0);
    // A mapped Host source cannot turn secure H2D into native D2D.
    Calls() = Recorder{};
    g_isAddrFlatDevice = true;
    device.driver.mapped = dst;
    assert(
        api.MemcpyAsync(
            dst, kLength, src, kLength, RT_MEMCPY_HOST_TO_DEVICE, nullptr, nullptr, nullptr, false, nullptr) == 0);
    assert(Calls().copies.empty() && Calls().largeCopies.size() == 1U);
    assert(Calls().largeCopies.front().bytes == kLength);
    assert(Calls().mappings == 0);
    g_isAddrFlatDevice = false;
    device.driver.mapped = nullptr;
    Calls() = Recorder{};
    assert(
        api.MemCopy2DAsync(dst, 1, src, 1, 1, kLength, nullptr, RT_MEMCPY_HOST_TO_DEVICE, RT_MEMCPY_HOST_TO_DEVICE) ==
        0);
    assert(Calls().copies.empty() && Calls().largeCopies.size() == 1U);
    assert(Calls().largeCopies.front().bytes == kLength);
}
template <class Api>
void NativeFrameBoundaries(Api& api, Context& context, void* dst, void* src)
{
    for (bool ub : {false, true}) {
        Runtime::Instance()->ub = ub;
        const std::uint64_t native = ub ? 268435456U : 67108864U;
        const std::uint64_t effective = native - 40U;
        for (auto kind : {RT_MEMCPY_HOST_TO_DEVICE, RT_MEMCPY_DEVICE_TO_HOST}) {
            for (const auto bytes : {effective, effective + 1U, native, native + 1U}) {
                Calls() = Recorder{};
                assert(api.MemcpyAsync(dst, bytes, src, bytes, kind, nullptr, nullptr,
                    nullptr, false, nullptr) == RT_ERROR_NONE);
                if (bytes == effective) {
                    assert(Calls().largeCopies.empty() && Calls().copies.size() == 1U);
                    const auto& copy = Calls().copies.front();
                    assert(copy.bytes == bytes && copy.maximum == native);
                } else {
                    assert(Calls().copies.empty() && Calls().largeCopies.size() == 1U);
                    const auto& copy = Calls().largeCopies.front();
                    assert(copy.bytes == bytes && copy.maximum == native);
                    assert(copy.src == src && copy.dst == dst && copy.stream == context.stream);
                }
            }
        }
    }
    for (const auto bytes : {65U, 66U}) {
        Calls() = Recorder{};
        Calls().limit = 65U;
        assert(api.MemcpyAsync(dst, bytes, src, bytes, RT_MEMCPY_HOST_TO_DEVICE, nullptr,
            nullptr, nullptr, false, nullptr) == RT_ERROR_NONE);
        assert(Calls().copies.size() == (bytes == 65U ? 1U : 0U));
        assert(Calls().largeCopies.size() == (bytes == 65U ? 0U : 1U));
    }
}
void FrameGeometryBoundaries()
{
    struct Case { std::uint64_t threshold, native, effective, slice, wire; };
    const Case cases[] = {
        {1U, 67108864U, 1U, 1U, 128U},
        {63U, 67108864U, 63U, 63U, 128U},
        {64U, 67108864U, 64U, 64U, 128U},
        {65U, 67108864U, 65U, 64U, 128U},
        {16777216U, 67108864U, 16777216U, 16777216U, 16777280U},
        {67108864U, 67108864U, 67108800U, 67108800U, 67108864U},
        {268435456U, 67108864U, 67108800U, 67108800U, 67108864U},
        {268435456U, 268435456U, 268435392U, 268435392U, 268435456U},
        {256U, 192U, 128U, 128U, 192U}
    };
    for (const auto& test : cases) {
        secure_dma::CopyGeometry geometry;
        assert(secure_dma::CalculateLargeCopyGeometry(test.threshold, test.native, geometry));
        assert(geometry.effectiveLimit == test.effective);
        assert(geometry.plainSlice == test.slice && geometry.wireFrame == test.wire);
    }
    secure_dma::CopyGeometry invalid;
    for (auto native : {0U, 64U, 65U, 268435457U}) {
        assert(!secure_dma::CalculateLargeCopyGeometry(16U, native, invalid));
    }
    assert(!secure_dma::CalculateLargeCopyGeometry(0U, 67108864U, invalid));
    assert(!secure_dma::CalculateLargeCopyGeometry(268435457U, 67108864U, invalid));
}

int main()
{
    FrameGeometryBoundaries();
    // Reserve address space only: neither the fixture nor the production loops read/write payload bytes.
    void* src = mmap(nullptr, kLength, PROT_NONE, MAP_PRIVATE | MAP_ANON, -1, 0);
    void* dst = mmap(nullptr, kLength, PROT_NONE, MAP_PRIVATE | MAP_ANON, -1, 0);
    assert(src != MAP_FAILED && dst != MAP_FAILED);
    Device device;
    Context context;
    Stream stream, explicitStream;
    stream.device = explicitStream.device = &device;
    stream.context = explicitStream.context = &context;
    context.stream = &stream;
    Current() = &context;
    ApiImpl base;
    ApiImplDavid david;
    // Even at the largest requested threshold, an original request beyond the
    // native ceiling must reach one secure pipeline before any native slicing.
    Calls() = Recorder{};
    secure_dma::Engine wholeRequest;
    assert(wholeRequest.CopySync(dst, src, kUnit + 1U, secure_dma::Direction::kH2D, &stream) == RT_ERROR_NONE);
    assert(Calls().copies.empty() && Calls().largeCopies.size() == 1U);
    assert(Calls().largeCopies.front().bytes == kUnit + 1U);
    AsyncCases(base, device, context, explicitStream, dst, src);
    AsyncCases(david, device, context, explicitStream, dst, src);
    NativeFrameBoundaries(base, context, dst, src);
    NativeFrameBoundaries(david, context, dst, src);
    for (auto direction : {secure_dma::Direction::kH2D, secure_dma::Direction::kD2H}) {
        for (auto bytes : {std::uint64_t(1), kUnit - 64U, kUnit - 63U, kUnit - 40U, kUnit - 39U, kUnit, kUnit + 1, kLength}) {
            Calls() = Recorder{};
            secure_dma::Engine engine;
            assert(engine.CopySync(dst, src, bytes, direction, &stream) == 0);
            if (bytes <= kUnit - 40U) {
                Check(dst, src, &stream, kUnit, true, true, bytes);
                assert(Calls().copies.size() == 1U);
            } else {
                assert(Calls().copies.empty() && Calls().largeCopies.size() == 1U);
                assert(Calls().largeCopies.front().bytes == bytes);
            }
        }
    }
    Calls() = Recorder{};
    Calls().failAt = 1;
    secure_dma::Engine engine;
    assert(engine.CopySync(dst, src, kLength, secure_dma::Direction::kH2D, &stream) == RT_ERROR_MEMORY_ALLOCATION);
    assert(Calls().copies.empty() && Calls().largeCopies.size() == 1U);
    Calls() = Recorder{};
    Calls().limit = kUnit - 1;
    secure_dma::Engine bounded;
    assert(bounded.CopySync(dst, src, kLength, secure_dma::Direction::kH2D, &stream) == RT_ERROR_NONE);
    assert(Calls().copies.empty() && Calls().largeCopies.size() == 1);
    assert(Calls().largeCopies[0].bytes == kLength && Calls().largeCopies[0].synchronous);
    Calls() = Recorder{};
    assert(engine.CopySync(nullptr, src, 1, secure_dma::Direction::kH2D, &stream) == RT_ERROR_INVALID_VALUE);
    assert(engine.CopySync(dst, src, 0, secure_dma::Direction::kH2D, &stream) == RT_ERROR_INVALID_VALUE);
    assert(engine.CopySync(dst, src, UINT64_MAX, secure_dma::Direction::kH2D, &stream) == RT_ERROR_INVALID_VALUE);
    assert(Calls().copies.empty());
    assert(munmap(src, kLength) == 0 && munmap(dst, kLength) == 0);
}
