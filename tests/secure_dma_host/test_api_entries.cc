#include "route_test_helpers.hpp"
// Compile the real ApiImpl function bodies from api_impl.cc into this fake-device test.
#include "api_entry_fixture.hpp"
#include "memory/secure_dma/secure_dma_engine.h"
#include "memory/secure_dma/secure_dma_completion.h"
#include <algorithm>
#include <cassert>
#include <cstdlib>
#include <vector>

namespace cce { namespace runtime {
#include "api_entries.generated.inc"
}}
using namespace cce::runtime;
using namespace secure_dma;

int main() {
    setenv("ASCEND_SECURE_MEMCPY_KEY", "0000000000000000000000000000000000000000000000000000000000000000", 1);
    setenv("ASCEND_SECURE_DMA_LOG", "off", 1);
    SetCopyLimits("256");
    Driver driver; Device device(driver, 0); Key key{}; key.valid = 1;
    Api api(device, key); auto engine = Engine::Create(api, device); assert(engine);
    Stream stream(&device); Context context(device, stream, engine);
    ApiEntryCurrentContext() = &context;
    ApiImpl entry;
    std::vector<std::uint8_t> input(257), output(257);
    for (std::size_t i = 0; i < input.size(); ++i) input[i] = static_cast<std::uint8_t>(i * 13U + 29U);

    const auto secureCopy = [&](rtMemcpyKind_t kind, int entryKind) {
        std::fill(output.begin(), output.end(), 0xCA);
        const std::size_t previousWire = driver.wirePayloads.size();
        rtError_t result = RT_ERROR_INVALID_VALUE;
        if (entryKind == 0) result = entry.MemCopySync(output.data(), 256, input.data(), 256, kind, 0);
        if (entryKind == 1) result = entry.MemCopySyncEx(output.data(), 256, input.data(), 256, kind);
        if (entryKind == 2) result = entry.MemCopy2DSync(output.data(), 16, input.data(), 16, 16, 16, kind, kind);
        if (entryKind == 3) result = entry.MemcpyHostTask(output.data(), 256, input.data(), 256, kind, &stream);
        assert(result == RT_ERROR_NONE);
        assert(std::equal(input.begin(), input.begin() + 256, output.begin()));
        assert(driver.wirePayloads.size() > previousWire);
        const auto& wire = driver.wirePayloads.back();
        assert(wire.size() == 296); // Exact 40-byte CTR1 header + 256-byte ciphertext.
        assert(!std::equal(input.begin(), input.begin() + 256, wire.begin() + 40));
        HostCompletion::ForgetStream(&stream);
    };
    secureCopy(RT_MEMCPY_HOST_TO_DEVICE, 0);
    secureCopy(RT_MEMCPY_DEVICE_TO_HOST_EX, 1);
    secureCopy(RT_MEMCPY_HOST_TO_DEVICE, 2);
    secureCopy(RT_MEMCPY_DEVICE_TO_HOST, 3);
    driver.locations[input.data()] = RT_MEMORY_LOC_HOST;
    driver.locations[output.data()] = RT_MEMORY_LOC_DEVICE;
    secureCopy(RT_MEMCPY_DEFAULT, 0);

    for (int entryKind = 0; entryKind != 4; ++entryKind) {
        std::fill(output.begin(), output.end(), 0xCA);
        const auto before = api.anchors.size();
        rtError_t result = RT_ERROR_INVALID_VALUE;
        if (entryKind == 0) result = entry.MemCopySync(output.data(), 257, input.data(), 257, RT_MEMCPY_HOST_TO_DEVICE, 0);
        if (entryKind == 1) result = entry.MemCopySyncEx(output.data(), 257, input.data(), 257, RT_MEMCPY_DEVICE_TO_HOST);
        if (entryKind == 2) result = entry.MemCopy2DSync(output.data(), 257, input.data(), 257, 257, 1, RT_MEMCPY_HOST_TO_DEVICE, RT_MEMCPY_HOST_TO_DEVICE);
        if (entryKind == 3) result = entry.MemcpyHostTask(output.data(), 257, input.data(), 257, RT_MEMCPY_DEVICE_TO_HOST, &stream);
        assert(result == RT_ERROR_NONE && input == output);
        assert(api.anchors.size() == before + 2);
        HostCompletion::ForgetStream(&stream);
    }
    // The actual batch loop selects sync for pageable Host memory and async for registered memory.
    // Distinct limits make the selection observable in real encryption and submitted piece counts.
    {
        setenv("ASCEND_SECURE_MEMCPY_ASYNC_MAX_BYTES", "512", 1);
        auto batchEngine = Engine::Create(api, device); assert(batchEngine);
        context.engine = batchEngine;
        std::vector<std::uint8_t> batchIn(513, 0x5B), batchOut(batchIn.size());
        void* srcs[] = {batchIn.data()}; void* dsts[] = {batchOut.data()};
        const std::size_t sizes[] = {batchIn.size()}, indexes[] = {0};
        const rtMemcpyBatchAttr attrs[] = {{}};
        driver.locations[batchOut.data()] = RT_MEMORY_LOC_DEVICE;
        for (bool pageable : {false, true}) {
            driver.locations[batchIn.data()] = pageable ? RT_MEMORY_LOC_UNREGISTERED : RT_MEMORY_LOC_HOST;
            std::fill(batchOut.begin(), batchOut.end(), 0);
            std::size_t failed = 99; rtError_t result = RT_ERROR_INVALID_VALUE;
            const auto before = api.anchors.size();
            assert(TryPrepareBatch(&context, dsts, srcs, sizes, 1, false, &failed, result) && result == 0);
            assert(entry.LoopMemcpyAsync(dsts, sizes, srcs, sizes, 1, attrs, indexes, 1, &failed, &stream) == 0);
            if (pageable) { assert(batchIn == batchOut); } // Pageable return includes Host/Device completion.
            assert(stream.Synchronize() == 0 && batchIn == batchOut);
            assert(api.anchors.size() == before + (pageable ? 3U : 2U));
            HostCompletion::ForgetStream(&stream);
        }
        batchEngine->Shutdown(); context.engine = engine;
    }
    const auto allocations = driver.deviceAllocs;
    const auto anchors = api.anchors.size();
    const auto wires = driver.wirePayloads.size();
    // A strided secure 2D shape cannot be represented by the flat protocol.
    assert(entry.MemCopy2DSync(output.data(), 17, input.data(), 16, 16, 16,
                               RT_MEMCPY_HOST_TO_DEVICE, RT_MEMCPY_HOST_TO_DEVICE) == RT_ERROR_FEATURE_NOT_SUPPORT);
    assert(driver.deviceAllocs == allocations && api.anchors.size() == anchors && driver.wirePayloads.size() == wires);
    // HostTask's non-Stars implementation queues a native host copy; secure mode must refuse it.
    device.david = false;
    Runtime::Instance()->stars = false;
    assert(entry.MemcpyHostTask(output.data(), 256, input.data(), 256,
                                RT_MEMCPY_HOST_TO_DEVICE, &stream) == RT_ERROR_FEATURE_NOT_SUPPORT);
    assert(driver.deviceAllocs == allocations && api.anchors.size() == anchors && driver.wirePayloads.size() == wires);
    Runtime::Instance()->stars = true;
    device.david = true;
    // Failed secure initialization must return the error at every public body, with no native copy.
    context.engine.reset();
    context.armingError = RT_ERROR_SECURE_MEMCPY_UNAVAILABLE;
    std::fill(output.begin(), output.end(), 0xCA);
    for (int entryKind = 0; entryKind != 4; ++entryKind) {
        rtError_t result = RT_ERROR_NONE;
        if (entryKind == 0) result = entry.MemCopySync(output.data(), 256, input.data(), 256, RT_MEMCPY_HOST_TO_DEVICE, 0);
        if (entryKind == 1) result = entry.MemCopySyncEx(output.data(), 256, input.data(), 256, RT_MEMCPY_DEVICE_TO_HOST);
        if (entryKind == 2) result = entry.MemCopy2DSync(output.data(), 16, input.data(), 16, 16, 16, RT_MEMCPY_HOST_TO_DEVICE, RT_MEMCPY_HOST_TO_DEVICE);
        if (entryKind == 3) result = entry.MemcpyHostTask(output.data(), 256, input.data(), 256, RT_MEMCPY_DEVICE_TO_HOST, &stream);
        assert(result == RT_ERROR_SECURE_MEMCPY_UNAVAILABLE);
        assert(driver.deviceAllocs == allocations && api.anchors.size() == anchors && driver.wirePayloads.size() == wires);
        assert(std::all_of(output.begin(), output.end(), [](std::uint8_t value) { return value == 0xCA; }));
    }
    context.armingError = RT_ERROR_NONE;
    // Native behavior when the secure switch is off reaches Driver with plaintext.
    const auto nativeWire = driver.wirePayloads.size();
    std::fill(output.begin(), output.end(), 0);
    assert(entry.MemCopySync(output.data(), 256, input.data(), 256, RT_MEMCPY_HOST_TO_DEVICE, 0) == RT_ERROR_NONE);
    assert(std::equal(input.begin(), input.begin() + 256, output.begin()));
    assert(driver.wirePayloads.size() == nativeWire);
    const auto& native = driver.transfers.back();
    assert(native.category == Driver::TransferCategory::kOther && native.bytes == 256U);
    assert(native.src == reinterpret_cast<std::uintptr_t>(input.data()));
    assert(native.dst == reinterpret_cast<std::uintptr_t>(output.data()));
    assert(native.kind == RT_MEMCPY_HOST_TO_DEVICE);
    assert(api.anchors.size() == anchors);
    ApiEntryCurrentContext() = nullptr;
    engine->Shutdown();
}
