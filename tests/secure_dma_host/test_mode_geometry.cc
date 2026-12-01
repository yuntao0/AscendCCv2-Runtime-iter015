#include "api.hpp"
#include "context.hpp"
#include "memory/secure_dma/secure_dma_route.h"
#include "model/capture_model.hpp"
#include "memory/secure_dma/secure_dma_engine.h"
#include <cstdio>
using namespace secure_dma;
using namespace cce::runtime;
namespace {
int failures = 0;
void Check(bool ok, const char* why)
{
    if (!ok) {
        ++failures;
        std::printf("FAIL: %s\n", why);
    }
}
} // namespace
int main()
{
    setenv("ASCEND_SECURE_MEMCPY_KEY", "0000000000000000000000000000000000000000000000000000000000000000", 1);
    setenv("ASCEND_SECURE_DMA_LOG", "off", 1);
    setenv("ASCEND_SECURE_MEMCPY_ASYNC_MAX_BYTES", "268435456", 1);
    setenv("ASCEND_SECURE_MEMCPY_SYNC_MAX_BYTES", "268435456", 1);
    Driver driver;
    Device device(driver, 0);
    Key key{};
    key.valid = 1;
    Api api(device, key);
    auto engine = Engine::Create(api, device);
    for (auto native : {67108864ULL, 268435456ULL})
        for (auto length : {native - 65, native - 64, native - 63, native - 41, native - 40, native - 39, native})
            Check(
                engine->CheckSize(length, false, native) ==
                    (length <= native - 40 ? RT_ERROR_NONE : RT_ERROR_FEATURE_NOT_SUPPORT),
                "eager precheck includes only 40-byte CTR1 overhead");
    for (auto native : {67108864ULL, 268435456ULL})
        for (auto threshold :
             {1ULL, 63ULL, 64ULL, 65ULL, 16777216ULL, native - 65, native - 64, native - 63, native - 41, native - 40,
              native - 39, native})
            for (auto mode : {CopyMode::kEager, CopyMode::kCapture}) {
                CopyGeometry small, large;
                const auto overhead = mode == CopyMode::kEager ? 40U : 64U;
                const auto limit = std::min(threshold, native - overhead);
                Check(CalculateSmallCopyGeometry(threshold, native, mode, small), "small mode geometry valid");
                Check(
                    small.effectiveLimit == limit && small.plainSlice == limit &&
                        small.wireFrame == (mode == CopyMode::kEager ? limit + 40 : (limit + 127) & ~UINT64_C(63)),
                    "whole small geometry does not apply large alignment");
                Check(CalculateLargeCopyGeometry(threshold, native, large), "large geometry valid");
                auto slice = std::min(threshold, native - 64);
                if (slice >= 64)
                    slice -= slice % 64;
                Check(
                    large.plainSlice == slice && large.wireFrame == ((slice + 127) & ~UINT64_C(63)),
                    "large retains positive sub-64 slice and aligned frames");
                for (auto length : {limit - 1, limit, limit + 1})
                    if (length)
                        Check(
                            engine->CheckSize(length, false, native, mode) ==
                                (length <= native - overhead ? 0 : RT_ERROR_FEATURE_NOT_SUPPORT),
                            "mode-aware Engine precheck ceiling");
            }
    for (bool graph : {false, true})
        for (auto direction : {Direction::kH2D, Direction::kD2H}) {
            Stream stream(&device);
            CaptureModel model;
            std::vector<std::uint8_t> input(152, 0x39), output(152, 0xce);
            auto before = api.anchors.size(), executed = api.executedOperators.size();
            auto result =
                graph ? engine->PrepareCaptured(output.data(), input.data(), 152, direction, &stream, &model, 192) :
                        engine->CopyAsync(output.data(), input.data(), 152, direction, &stream, 192);
            Check(
                result == 0 && api.anchors.size() - before == (graph ? 2U : 1U),
                "192-byte native ceiling selects whole eager or fragmented graph");
            if (graph) {
                Check(
                    model.resources.size() == 1 && model.resources[0]->Activate(&stream),
                    "graph geometry resource activation");
                stream.Replay();
            } else
                stream.Run();
            Check(
                HostCompletion::WaitStream(&stream, 2000) == 0 && output == input,
                "geometry-selected real reader completes");
            for (std::size_t i = executed; i < api.executedOperators.size(); ++i)
                Check(
                    api.executedOperators[i] == (graph ? OperatorKind::kLarge : OperatorKind::kSmallEager),
                    "precheck and submission choose same per-mode geometry");
            HostCompletion::ForgetStream(&stream);
        }
    // Both changes of capture state are rejected before allocation or native
    // submission. The selected geometry never silently changes after Prepare.
    for (bool captured : {false, true}) {
        Stream stream(&device);
        CaptureModel model;
        Context context(device, stream, engine);
        AsyncCopyRoute route;
        std::vector<std::uint8_t> input(152, 0x71), output(152, 0xce);
        rtError_t result = RT_ERROR_NONE;
        stream.capturing = captured;
        stream.model = captured ? &model : nullptr;
        const auto allocations = driver.deviceAllocs;
        const auto anchors = api.anchors.size();
        Check(
            route.Prepare(&context, &stream, output.data(), input.data(), 152, RT_MEMCPY_HOST_TO_DEVICE, result) &&
                result == RT_ERROR_NONE,
            "route freezes original capture mode");
        stream.capturing = !captured;
        const bool handled = route.TryLargeCopy(192, result);
        if (!handled) {
            result = route.Submit(output.data(), input.data(), 152);
        }
        Check(
            result == RT_ERROR_FEATURE_NOT_SUPPORT,
            "both capture-state changes reject instead of switching wire geometry");
        Check(
            driver.deviceAllocs == allocations && api.anchors.size() == anchors && model.resources.empty() &&
                stream.tasks.empty(),
            "changed mode rejects before private allocation, graph resource or native task");
        Check(
            std::all_of(output.begin(), output.end(), [](auto byte) { return byte == 0xce; }),
            "changed mode never accesses business output");
        HostCompletion::ForgetStream(&stream);
    }
    std::printf("mode geometry: %d failures\n", failures);
    return failures ? 1 : 0;
}
