#include "memory/secure_dma/secure_dma_engine.h"
#include "memory/secure_dma/secure_dma_completion.h"
#include "memory/secure_dma/secure_dma_route.h"
#include "api.hpp"
#include "context.hpp"
#include "model/capture_model.hpp"
#include "stream.hpp"
#include <algorithm>
#include <cassert>
#include <cstring>
#include <cstdlib>
#include <vector>
using namespace secure_dma;
using namespace cce::runtime;
int main()
{
    unsetenv("ASCEND_SECURE_MEMCPY_MAX_BYTES");
    setenv("ASCEND_SECURE_MEMCPY_KEY", "0000000000000000000000000000000000000000000000000000000000000000", 1);
    setenv("ASCEND_SECURE_DMA_LOG", "off", 1);
    Driver driver;
    Device device(driver, 0);
    Key key{};
    key.valid = 1;
    Api api(device, key);
    Stream stream(&device);
    std::vector<std::uint8_t> source(257, 73), target(257, 0);
    // A threshold not divisible by 64 remains the small-copy decision boundary,
    // while a large request uses aligned 64-byte plaintext slices.
    setenv("ASCEND_SECURE_MEMCPY_SYNC_MAX_BYTES", "65", 1);
    setenv("ASCEND_SECURE_MEMCPY_ASYNC_MAX_BYTES", "65", 1);
    auto nonAligned = Engine::Create(api, device);
    assert(nonAligned);
    const auto nonAlignedBefore = api.anchors.size();
    const auto nonAlignedWireBefore = driver.wirePayloads.size();
    assert(nonAligned->CopyAsync(target.data(), source.data(), 130, Direction::kH2D, &stream) == RT_ERROR_NONE);
    assert(stream.Synchronize() == RT_ERROR_NONE);
    assert(api.anchors.size() - nonAlignedBefore == 3U);
    assert(std::equal(source.begin(), source.begin() + 130, target.begin()));
    assert(target[130] == 0);
    assert(driver.wirePayloads.size() - nonAlignedWireBefore == 3U);
    for (std::size_t i = 0; i < 3U; ++i) {
        const auto& frame = driver.wirePayloads[nonAlignedWireBefore + i];
        assert(frame.size() == 128U);
        SlotHeader header{};
        std::memcpy(&header, frame.data() + 24U, sizeof(header));
        assert(header.cipherLength == (i == 2U ? 2U : 64U));
        assert(std::all_of(frame.begin() + 64U + header.cipherLength, frame.end(),
            [](std::uint8_t byte) { return byte == 0U; }));
    }
    HostCompletion::ForgetStream(&stream);
    const auto atThreshold = api.anchors.size();
    const auto atThresholdWire = driver.wirePayloads.size();
    assert(nonAligned->CopySync(target.data(), source.data(), 65U, Direction::kH2D, &stream) == RT_ERROR_NONE);
    assert(api.anchors.size() - atThreshold == 1U);
    assert(driver.wirePayloads.size() - atThresholdWire == 1U && driver.wirePayloads.back().size() == 65U + 40U);
    HostCompletion::ForgetStream(&stream);
    nonAligned->Shutdown();
    // Retain sub-alignment thresholds instead of rounding their slice down to zero.
    setenv("ASCEND_SECURE_MEMCPY_SYNC_MAX_BYTES", "1", 1);
    setenv("ASCEND_SECURE_MEMCPY_ASYNC_MAX_BYTES", "63", 1);
    auto tiny = Engine::Create(api, device);
    assert(tiny);
    const auto tinyBefore = api.anchors.size();
    assert(tiny->CopySync(target.data(), source.data(), 2U, Direction::kH2D, &stream) == RT_ERROR_NONE);
    assert(api.anchors.size() - tinyBefore == 2U);
    HostCompletion::ForgetStream(&stream);
    const auto shortBefore = api.anchors.size();
    assert(tiny->CopyAsync(target.data(), source.data(), 127U, Direction::kD2H, &stream) == RT_ERROR_NONE);
    assert(stream.Synchronize() == RT_ERROR_NONE);
    assert(api.anchors.size() - shortBefore == 3U);
    HostCompletion::ForgetStream(&stream);
    tiny->Shutdown();
    for (bool syncLarger : {false, true}) {
        setenv("ASCEND_SECURE_MEMCPY_SYNC_MAX_BYTES", syncLarger ? "512" : "256", 1);
        setenv("ASCEND_SECURE_MEMCPY_ASYNC_MAX_BYTES", syncLarger ? "256" : "512", 1);
        auto engine = Engine::Create(api, device);
        assert(engine);
        // An existing Context retains both limits after later environment changes.
        setenv("ASCEND_SECURE_MEMCPY_SYNC_MAX_BYTES", "1024", 1);
        setenv("ASCEND_SECURE_MEMCPY_ASYNC_MAX_BYTES", "1024", 1);
        for (bool synchronous : {true, false}) {
            std::fill(target.begin(), target.end(), 0);
            const auto before = api.anchors.size();
            const auto error =
                synchronous ? engine->CopySync(target.data(), source.data(), source.size(), Direction::kH2D, &stream) :
                              engine->CopyAsync(target.data(), source.data(), source.size(), Direction::kH2D, &stream);
            assert(error == RT_ERROR_NONE);
            assert(stream.Synchronize() == RT_ERROR_NONE && source == target);
            assert(api.anchors.size() - before == (synchronous == syncLarger ? 1U : 2U));
            HostCompletion::ForgetStream(&stream);
        }
        CaptureModel graph;
        stream.capturing = true;
        stream.model = &graph;
        const auto captured =
            engine->PrepareCaptured(target.data(), source.data(), source.size(), Direction::kD2H, &stream, &graph);
        assert(captured == RT_ERROR_NONE && graph.resources.size() == 1U);
        assert(stream.tasks.size() == (syncLarger ? 4U : 2U));
        std::fill(target.begin(), target.end(), 0);
        assert(graph.resources.front()->Activate(&stream));
        stream.Replay();
        assert(HostCompletion::WaitStream(&stream, 2000) == RT_ERROR_NONE && target == source);
        stream.capturing = false;
        stream.model = nullptr;
        stream.tasks.clear();
        graph.resources.front()->ReleaseCapture(true);
        graph.resources.clear();
        HostCompletion::ForgetStream(&stream);
        engine->Shutdown();
    }
    for (const char* name : {"ASCEND_SECURE_MEMCPY_SYNC_MAX_BYTES", "ASCEND_SECURE_MEMCPY_ASYNC_MAX_BYTES"}) {
        for (const char* invalid : {"", "0", "-1", "+1", " 64", "64 ", "16M", "268435457", "18446744073709551616"}) {
            setenv(name, invalid, 1);
            assert(!Engine::Create(api, device));
        }
        unsetenv(name);
    }
    auto defaults = Engine::Create(api, device);
    assert(defaults);
    for (bool sync : {true, false}) {
        assert(defaults->CheckSize(16ULL << 20U, sync) == 0);
        assert(defaults->CheckSize((16ULL << 20U) + 1, sync) == RT_ERROR_FEATURE_NOT_SUPPORT);
    }
    defaults->Shutdown();
    for (const char* legacy : {"", "16777216"}) {
        setenv("ASCEND_SECURE_MEMCPY_MAX_BYTES", legacy, 1);
        assert(!Engine::Create(api, device));
    }
    unsetenv("ASCEND_SECURE_MEMCPY_MAX_BYTES");
    setenv("ASCEND_SECURE_MEMCPY_SYNC_MAX_BYTES", "256", 1);
    setenv("ASCEND_SECURE_MEMCPY_ASYNC_MAX_BYTES", "512", 1);
    auto engine = Engine::Create(api, device);
    assert(engine);
    Context context(device, stream, engine);
    void* srcs[] = {source.data(), source.data()};
    void* dsts[] = {target.data(), target.data()};
    driver.locations[source.data()] = RT_MEMORY_LOC_HOST;
    driver.locations[target.data()] = RT_MEMORY_LOC_DEVICE;
    const std::size_t sizes[] = {200, 300};
    std::size_t failed = 99;
    rtError_t result;
    const auto before = driver.deviceAllocs;
    assert(TryPrepareBatch(&context, dsts, srcs, sizes, 2, true, &failed, result));
    assert(result == RT_ERROR_NONE);
    assert(TryPrepareBatch(&context, dsts, srcs, sizes, 2, false, &failed, result) && result == 0);
    driver.locations[source.data()] = RT_MEMORY_LOC_UNREGISTERED;
    assert(TryPrepareBatch(&context, dsts, srcs, sizes, 2, false, &failed, result));
    assert(result == RT_ERROR_NONE);
    const std::size_t invalidSizes[] = {200, 0};
    assert(TryPrepareBatch(&context, dsts, srcs, invalidSizes, 2, false, &failed, result));
    assert(result == RT_ERROR_INVALID_VALUE && failed == 1);
    assert(driver.deviceAllocs == before);
    engine->Shutdown();
    setenv("ASCEND_SECURE_MEMCPY_SYNC_MAX_BYTES", "268435456", 1);
    setenv("ASCEND_SECURE_MEMCPY_ASYNC_MAX_BYTES", "67108864", 1);
    context.engine = Engine::Create(api, device);
    assert(context.engine);
    assert(context.engine->CheckSize(268435456 - 64, true) == RT_ERROR_NONE);
    assert(context.engine->CheckSize(268435456 - 39, true) == RT_ERROR_FEATURE_NOT_SUPPORT);
    assert(context.engine->CheckSize(268435456, true) == RT_ERROR_FEATURE_NOT_SUPPORT);
    Runtime::Instance()->ub = false;
    assert(context.engine->CheckSize(67108800U, false) == RT_ERROR_NONE);
    assert(context.engine->CheckSize(67108825U, false) == RT_ERROR_FEATURE_NOT_SUPPORT);
    assert(context.engine->CheckSize(67108864U, false) == RT_ERROR_FEATURE_NOT_SUPPORT);
    Runtime::Instance()->ub = true;
    assert(context.engine->CheckSize(67108864U, false) == RT_ERROR_NONE);
    assert(context.engine->CheckSize(153U, false, 192U) == RT_ERROR_FEATURE_NOT_SUPPORT);
    assert(context.engine->CheckSize(128U, false, 192U) == RT_ERROR_NONE);
    const std::size_t huge[] = {2ULL * 268435456 + 37};
    assert(TryPrepareBatch(&context, dsts, srcs, huge, 1, true, &failed, result) && result == 0);
    // Pageable async uses the sync limit and 256 MiB slices, even on non-UB platforms.
    for (bool ub : {false, true}) {
        Runtime::Instance()->ub = ub;
        assert(TryPrepareBatch(&context, dsts, srcs, huge, 1, false, &failed, result) && result == 0);
    }
    driver.locations[source.data()] = RT_MEMORY_LOC_HOST;
    assert(TryPrepareBatch(&context, dsts, srcs, huge, 1, false, &failed, result));
    assert(result == RT_ERROR_NONE);
    Runtime::Instance()->ub = false;
    assert(TryPrepareBatch(&context, dsts, srcs, huge, 1, false, &failed, result) && result == 0);
    assert(driver.deviceAllocs == before);
    context.engine->Shutdown();
}
