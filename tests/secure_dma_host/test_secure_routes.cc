#include "route_test_helpers.hpp"
#include "memory/secure_dma/secure_dma_engine.h"
#include "memory/secure_dma/secure_dma_route.h"
#include "memory/secure_dma/secure_dma_completion.h"
#include "api.hpp"
#include "context.hpp"
#include "model/capture_model.hpp"
#include "uvm_callback.hpp"
#include <algorithm>
#include <atomic>
#include <cassert>
#include <chrono>
#include <cstdlib>
#include <thread>
#include <vector>
using namespace secure_dma;
using namespace cce::runtime;
template<class F> void Until(F f) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (!f()) { assert(std::chrono::steady_clock::now() < deadline); std::this_thread::yield(); }
}
int main() {
    setenv("ASCEND_SECURE_MEMCPY_KEY", "0000000000000000000000000000000000000000000000000000000000000000", 1);
    setenv("ASCEND_SECURE_DMA_LOG", "off", 1);
    SetCopyLimits("512");
    // Removed path selectors cannot disable secure encryption or re-enable the chunked implementation.
    Driver driver; Device device(driver, 0); Key key{}; key.valid = 1;
    Api api(device, key); auto engine = Engine::Create(api, device); assert(engine);
    Stream stream(&device); Context context(device, stream, engine);
    std::vector<std::uint8_t> input(512), output(512);
    for (unsigned i = 0; i < input.size(); ++i) { input[i] = static_cast<std::uint8_t>(i * 17U + 91U); }
    for (bool synchronous : {false, true}) {
        for (bool twoDimensional : {false, true}) {
            for (auto kind : {RT_MEMCPY_HOST_TO_DEVICE, RT_MEMCPY_DEVICE_TO_HOST,
                              RT_MEMCPY_HOST_TO_DEVICE_EX, RT_MEMCPY_DEVICE_TO_HOST_EX, RT_MEMCPY_DEFAULT}) {
                std::fill(output.begin(), output.end(), 0xAD);
                driver.locations[input.data()] = kind == RT_MEMCPY_DEFAULT ? RT_MEMORY_LOC_DEVICE : RT_MEMORY_LOC_HOST;
                rtError_t result = RT_ERROR_INVALID_VALUE;
                bool handled =
                    twoDimensional ?
                        (synchronous ?
                             TryRoute2dSync(&context, output.data(), 32, input.data(), 32, 32, 16, kind, result) :
                             TestCopy2dAsync(
                                 &context, &stream, output.data(), 32, input.data(), 32, 32, 16, kind, result)) :
                        (synchronous ?
                             TryRouteSync(&context, output.data(), input.data(), 512, kind, result) :
                             TestCopyAsync(&context, &stream, output.data(), input.data(), 512, kind, result));
                assert(handled && result == RT_ERROR_NONE);
                if (!synchronous) { assert(stream.Synchronize() == RT_ERROR_NONE); }
                assert(input == output && !driver.wirePayloads.empty());
                const auto& wire = driver.wirePayloads.back();
                assert(wire.size() == input.size() + 40 && !std::equal(input.begin(), input.end(), wire.begin() + 40));
                HostCompletion::ForgetStream(&stream);
            }
        }
    }
    // DEFAULT must infer H2D too, while same-side copies remain outside the encrypted transport.
    driver.locations[input.data()] = RT_MEMORY_LOC_HOST;
    driver.locations[output.data()] = RT_MEMORY_LOC_DEVICE;
    rtError_t result = RT_ERROR_NONE;
    assert(TryRouteSync(&context, output.data(), input.data(), 512, RT_MEMCPY_DEFAULT, result) && result == 0);
    driver.locations[input.data()] = RT_MEMORY_LOC_DEVICE;
    assert(!TryRouteSync(&context, output.data(), input.data(), 512, RT_MEMCPY_DEFAULT, result));
    driver.failAttributes = true;
    assert(TryRouteSync(&context, output.data(), input.data(), 512, RT_MEMCPY_DEFAULT, result) && result != 0);
    driver.failAttributes = false;
    // The actual API wire ceiling must reach both eager and captured Engine
    // routes. A 192-byte native frame leaves 128 bytes of plaintext although
    // this Context's frozen requested threshold is 512 bytes.
    for (auto kind : {RT_MEMCPY_HOST_TO_DEVICE, RT_MEMCPY_DEVICE_TO_HOST}) {
        for (bool capture : {false, true}) {
            CaptureModel boundedGraph;
            stream.capturing = capture;
            stream.model = capture ? &boundedGraph : nullptr;
            std::fill(output.begin(), output.end(), 0xAD);
            const auto before = api.anchors.size();
            const auto wireBefore = driver.wirePayloads.size();
            assert(TestCopyAsync(&context, &stream, output.data(), input.data(), 129U, kind, result, 192U));
            assert(result == RT_ERROR_NONE && api.anchors.size() == before + (capture ? 2U : 1U));
            if (capture) {
                assert(boundedGraph.resources.size() == 1U);
                assert(boundedGraph.resources.front()->Activate(&stream));
                stream.Replay();
            }
            assert((capture ? HostCompletion::WaitStream(&stream, 2000) : stream.Synchronize()) == RT_ERROR_NONE);
            assert(std::equal(input.begin(), input.begin() + 129, output.begin()) && output[129] == 0xAD);
            assert(driver.wirePayloads.size() == wireBefore + (capture ? 2U : 1U));
            assert(driver.wirePayloads[wireBefore].size() == (capture ? 192U : 169U));
            if (capture) { assert(driver.wirePayloads[wireBefore + 1U].size() == 128U); }
            if (capture) {
                stream.tasks.clear();
                boundedGraph.resources.front()->ReleaseCapture(true);
                boundedGraph.resources.clear();
            }
            stream.capturing = false;
            stream.model = nullptr;
            HostCompletion::ForgetStream(&stream);
        }
    }
    // Context configuration is frozen: later environment changes cannot turn a large request into one whole copy.
    SetCopyLimits("1024");
    std::vector<std::uint8_t> largeInput(544, 0x5A), largeOutput(544);
    for (bool synchronous : {false, true}) {
        const auto before = api.anchors.size();
        std::fill(largeOutput.begin(), largeOutput.end(), 0);
        assert(
            (synchronous ?
                 TryRouteSync(&context, largeOutput.data(), largeInput.data(), 513, RT_MEMCPY_HOST_TO_DEVICE, result) :
                 TestCopyAsync(&context, &stream, largeOutput.data(), largeInput.data(), 513, RT_MEMCPY_DEVICE_TO_HOST, result)));
        assert(result == RT_ERROR_NONE && stream.Synchronize() == RT_ERROR_NONE);
        assert(api.anchors.size() == before + 2);
        assert(std::equal(largeInput.begin(), largeInput.begin() + 513, largeOutput.begin()));
        assert(largeOutput.back() == 0);
        HostCompletion::ForgetStream(&stream);
    }
    const auto allocations = driver.deviceAllocs;
    const auto submissions = api.anchors.size();
    CaptureModel graph; graph.softwareSq = false; stream.capturing = true; stream.model = &graph;
    assert(TestCopyAsync(&context, &stream, largeOutput.data(), largeInput.data(), 513, RT_MEMCPY_HOST_TO_DEVICE, result));
    assert(result == RT_ERROR_FEATURE_NOT_SUPPORT && graph.resources.empty() && graph.terminated);
    assert(TryRouteSync(&context, output.data(), input.data(), 512, RT_MEMCPY_HOST_TO_DEVICE, result));
    assert(result == RT_ERROR_FEATURE_NOT_SUPPORT);
    stream.capturing = false; stream.model = nullptr;
    const std::size_t sizes[] = {16, 513, 32}; std::size_t failed = 99;
    void* dsts[] = {output.data(), output.data(), output.data()};
    void* srcs[] = {input.data(), input.data(), input.data()};
    assert(TryPrepareBatch(&context, dsts, srcs, sizes, 3, true, &failed, result));
    assert(result == RT_ERROR_NONE);
    const std::size_t invalidSizes[] = {16, 0, 32};
    assert(TryPrepareBatch(&context, dsts, srcs, invalidSizes, 3, true, &failed, result));
    assert(result == RT_ERROR_INVALID_VALUE && failed == 1);
    assert(driver.deviceAllocs == allocations && api.anchors.size() == submissions && stream.tasks.empty());
    // Contiguous large 2D and DEFAULT/EX share the same original-request pipeline.
    for (bool synchronous : {false, true}) {
        for (auto kind : {RT_MEMCPY_HOST_TO_DEVICE, RT_MEMCPY_DEVICE_TO_HOST,
                          RT_MEMCPY_HOST_TO_DEVICE_EX, RT_MEMCPY_DEVICE_TO_HOST_EX, RT_MEMCPY_DEFAULT}) {
            std::fill(largeOutput.begin(), largeOutput.end(), 0);
            driver.locations[largeInput.data()] = RT_MEMORY_LOC_HOST;
            driver.locations[largeOutput.data()] = RT_MEMORY_LOC_DEVICE;
            const auto before = api.anchors.size();
            assert(synchronous ?
                TryRoute2dSync(&context, largeOutput.data(), 32, largeInput.data(), 32, 32, 17, kind, result) :
                TestCopy2dAsync(&context, &stream, largeOutput.data(), 32, largeInput.data(), 32, 32, 17, kind, result));
            assert(result == RT_ERROR_NONE && stream.Synchronize() == RT_ERROR_NONE);
            assert(largeInput == largeOutput && api.anchors.size() == before + 2);
            HostCompletion::ForgetStream(&stream);
        }
    }
    assert(TryRoute2dSync(&context, output.data(), UINT64_MAX, input.data(), UINT64_MAX,
                         UINT64_MAX, 2, RT_MEMCPY_HOST_TO_DEVICE, result) && result == RT_ERROR_INVALID_VALUE);
    assert(TryRoute2dSync(&context, output.data(), 33, input.data(), 32, 32, 16, RT_MEMCPY_HOST_TO_DEVICE, result));
    assert(result == RT_ERROR_FEATURE_NOT_SUPPORT);
    UvmCallback::Marked() = input.data();
    assert(TryRouteSync(&context, output.data(), input.data(), 512, RT_MEMCPY_HOST_TO_DEVICE, result) && result != 0);
    UvmCallback::Marked() = nullptr;
    assert(TryRouteSync(&context, output.data(), input.data(), 512, RT_MEMCPY_MANAGED, result) && result != 0);
    device.david = false;
    assert(TryRouteSync(&context, output.data(), input.data(), 512, RT_MEMCPY_HOST_TO_DEVICE, result));
    assert(result == RT_ERROR_FEATURE_NOT_SUPPORT);
    device.david = true;
    // Switch off preserves original routing; failed arming never falls through to a plaintext copy.
    context.engine.reset();
    assert(!TryRouteSync(&context, output.data(), input.data(), 512, RT_MEMCPY_HOST_TO_DEVICE, result));
    assert(!TryPrepareBatch(&context, dsts, srcs, sizes, 3, true, &failed, result));
    context.armingError = RT_ERROR_SECURE_MEMCPY_UNAVAILABLE;
    assert(TryRouteSync(&context, output.data(), input.data(), 512, RT_MEMCPY_HOST_TO_DEVICE, result) && result != 0);
    // DEFAULT requests that are conclusively same-side stay native even when secure arming failed.
    for (auto location : {RT_MEMORY_LOC_HOST, RT_MEMORY_LOC_DEVICE}) {
        driver.locations[input.data()] = location;
        driver.locations[output.data()] = location;
        assert(!TryRouteSync(&context, output.data(), input.data(), 512, RT_MEMCPY_DEFAULT, result));
        assert(!TryRoute2dSync(&context, output.data(), 32, input.data(), 32, 32, 16,
                               RT_MEMCPY_DEFAULT, result));
    }
    driver.locations[input.data()] = RT_MEMORY_LOC_HOST;
    driver.locations[output.data()] = RT_MEMORY_LOC_DEVICE;
    assert(TryRouteSync(&context, output.data(), input.data(), 512, RT_MEMCPY_DEFAULT, result));
    assert(result == RT_ERROR_SECURE_MEMCPY_UNAVAILABLE);
    assert(TryRoute2dSync(&context, output.data(), 32, input.data(), 32, 32, 16,
                          RT_MEMCPY_DEFAULT, result));
    assert(result == RT_ERROR_SECURE_MEMCPY_UNAVAILABLE);
    driver.failAttributes = true;
    assert(TryRouteSync(&context, output.data(), input.data(), 512, RT_MEMCPY_DEFAULT, result));
    assert(result == RT_ERROR_SECURE_MEMCPY_UNAVAILABLE);
    driver.failAttributes = false;
    assert(TryRouteSync(nullptr, output.data(), input.data(), 512, RT_MEMCPY_DEFAULT, result));
    assert(result == RT_ERROR_INVALID_VALUE);
    assert(TryRoute2dSync(nullptr, output.data(), 32, input.data(), 32, 32, 16,
                          RT_MEMCPY_DEFAULT, result));
    assert(result == RT_ERROR_INVALID_VALUE);
    context.armingError = RT_ERROR_NONE; context.engine = engine;
    // Native device completion is not enough for synchronous D2H: hold the ciphertext drain.
    HostCompletion::ForgetStream(&stream);
    driver.holdCipherReads = true; driver.cipherReadWaiting = false;
    std::fill(output.begin(), output.end(), 0xAD);
    std::atomic<bool> returned{false}; rtError_t syncResult = RT_ERROR_INVALID_VALUE;
    std::thread caller([&] {
        assert(TryRouteSync(&context, output.data(), input.data(), 512, RT_MEMCPY_DEVICE_TO_HOST, syncResult));
        returned = true;
    });
    Until([&] { return driver.cipherReadWaiting.load(); });
    assert(!returned.load() && output.front() == 0xAD);
    driver.holdCipherReads = false; caller.join();
    assert(syncResult == 0 && output == input);
    HostCompletion::ForgetStream(&stream);
    // Different route queues must retain the same ticket/native order on a shared Stream.
    // Pause the first request before its first native wait, then concurrently admit the other path.
    for (bool largeFirst : {false, true}) {
        Driver mixedDriver; Device mixedDevice(mixedDriver, 1); Api mixedApi(mixedDevice, key);
        SetCopyLimits("512");
        auto mixedEngine = Engine::Create(mixedApi, mixedDevice); assert(mixedEngine);
        Stream mixedStream(&mixedDevice);
        std::vector<std::uint8_t> largeSource(8 * 512 + 17, 0x67), largeTarget(largeSource.size());
        std::vector<std::uint8_t> smallSource(257, 0x9B), smallTarget(smallSource.size());
        std::atomic<bool> first{true}, paused{false}, release{false}, secondStarted{false};
        mixedApi.beforeValueWait = [&] {
            if (first.exchange(false)) { paused = true; Until([&] { return release.load(); }); }
        };
        rtError_t firstResult = RT_ERROR_INVALID_VALUE, secondResult = RT_ERROR_INVALID_VALUE;
        std::thread firstCaller([&] {
            firstResult = largeFirst ?
                mixedEngine->CopyAsync(largeTarget.data(), largeSource.data(), largeSource.size(), Direction::kH2D, &mixedStream) :
                mixedEngine->CopyAsync(smallTarget.data(), smallSource.data(), smallSource.size(), Direction::kD2H, &mixedStream);
        });
        Until([&] { return paused.load(); });
        std::thread secondCaller([&] {
            secondStarted = true;
            secondResult = largeFirst ?
                mixedEngine->CopyAsync(smallTarget.data(), smallSource.data(), smallSource.size(), Direction::kH2D, &mixedStream) :
                mixedEngine->CopyAsync(largeTarget.data(), largeSource.data(), largeSource.size(), Direction::kH2D, &mixedStream);
        });
        Until([&] { return secondStarted.load(); });
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        release = true;
        firstCaller.join(); secondCaller.join();
        assert(firstResult == RT_ERROR_NONE && secondResult == RT_ERROR_NONE);
        mixedApi.beforeValueWait = nullptr;
        assert(mixedStream.Synchronize() == RT_ERROR_NONE);
        assert(largeSource == largeTarget && smallSource == smallTarget);
        HostCompletion::ForgetStream(&mixedStream);
        mixedEngine->Shutdown();
    }
    engine->Shutdown();
    for (const char* invalid : {"", "0", "-1", "+1", " 64", "64 ", "16M", "4294967296", "18446744073709551616"}) {
        SetCopyLimits(invalid);
        assert(!Engine::Create(api, device));
    }
    // A new Engine reads a new limit; values above the default are not silently clamped.
    SetCopyLimits("1024");
    context.engine = Engine::Create(api, device); assert(context.engine);
    assert(
        context.engine->CheckSize(1024, true) == 0 &&
        context.engine->CheckSize(1025, true) == RT_ERROR_FEATURE_NOT_SUPPORT);
    context.engine->Shutdown();
    SetCopyLimits("33554432");
    context.engine = Engine::Create(api, device); assert(context.engine);
    assert(context.engine->CheckSize(33554432, true) == 0);
    assert(context.engine->CheckSize(33554433, true) == RT_ERROR_FEATURE_NOT_SUPPORT);
    context.engine->Shutdown();
}
