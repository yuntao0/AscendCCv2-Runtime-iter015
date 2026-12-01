#include "memory/secure_dma/secure_dma_engine.h"
#include "memory/secure_dma/secure_dma_completion.h"
#include "memory/secure_dma/secure_dma_large_protocol.h"
#include "model/capture_model.hpp"
#include "api.hpp"
#include <algorithm>
#include <array>
#include <atomic>
#include <cassert>
#include <cstdlib>
#include <chrono>
#include <set>
#include <vector>
#include <thread>

using namespace secure_dma;
using namespace secure_dma::large;
using namespace cce::runtime;
namespace {
template <class Check>
void Until(Check check)
{
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (!check()) {
        assert(std::chrono::steady_clock::now() < deadline);
        std::this_thread::yield();
    }
}
struct Fixture {
    Driver driver;
    Device device{driver, 0};
    Key key{};
    Api api;
    std::shared_ptr<Engine> engine;
    Fixture() : api(device, ValidKey()), engine(Engine::Create(api, device)) { assert(engine); }
    Key ValidKey()
    {
        key.valid = 1;
        return key;
    }
};

// Removing graph support, freeing at round completion, sharing nodes' slots, using stale input,
// resetting a D2H nonce or executing a stale worker in the next round breaks these observations.
void RetainedNodes()
{
    Fixture f;
    Stream capture(&f.device), replayA(&f.device), replayB(&f.device);
    replayA.id = 51;
    replayB.id = 52;
    std::vector<uint8_t> source(785), device(source.size()), target(source.size());
    std::set<std::array<uint8_t, kNonceBytes>> nonces;
    {
        CaptureModel graph;
        assert(
            f.engine->PrepareCaptured(device.data(), source.data(), source.size(), Direction::kH2D, &capture, &graph) ==
            RT_ERROR_NONE);
        assert(
            f.engine->PrepareCaptured(target.data(), device.data(), target.size(), Direction::kD2H, &capture, &graph) ==
            RT_ERROR_NONE);
        assert(graph.resources.size() == 2 && capture.tasks.size() == 16);
        for (const auto& resource : graph.resources) {
            assert(resource->RequiresExclusiveReplay());
        }
        assert(!HostCompletion::Snapshot(&capture)); // Capture records, it does not activate workers.
        assert(f.driver.deviceAllocs == 2 && f.driver.hostAllocs == 2);
        std::set<uint64_t> slots;
        for (size_t i = 0; i < f.api.anchors.size(); ++i) {
            const auto* ctrl = reinterpret_cast<const LargeCopyDescriptor*>(f.api.anchors[i]);
            slots.insert(ctrl->deviceSlotAddr);
            assert(ctrl->totalLength == (i % 4 == 3 ? 17U : 256U));
            if (i % 4 >= 2) {
                assert(
                    ctrl->deviceSlotAddr ==
                    reinterpret_cast<const LargeCopyDescriptor*>(f.api.anchors[i - 2])->deviceSlotAddr);
            }
            const auto native = capture.tasks[i * 2 + 1];
            capture.tasks[i * 2 + 1] = [&, native, ctrl] {
                {
                    std::lock_guard<std::mutex> lock(f.driver.mutex);
                    std::array<uint8_t, kNonceBytes> nonce{};
                    const auto* frameNonce = reinterpret_cast<const SlotHeader*>(ctrl->deviceSlotAddr + 24U)->nonce;
                const auto* usedNonce = ctrl->direction == static_cast<uint32_t>(Direction::kH2D) ? frameNonce : ctrl->nonce;
                std::copy(usedNonce, usedNonce + kNonceBytes, nonce.begin());
                    assert(nonces.insert(nonce).second);
                }
                native();
            };
        }
        assert(slots.size() == 4); // Two independent slots for EACH original copy node.
        for (unsigned round = 0; round < 12; ++round) {
            auto& replay = round % 2 == 0 ? replayA : replayB;
            for (size_t i = 0; i < source.size(); ++i) {
                source[i] = uint8_t(i * 131U + round * 17U);
            }
            std::fill(target.begin(), target.end(), 0xCD);
            for (const auto& resource : graph.resources) {
                assert(resource->CanActivate() && resource->Activate(&replay));
                assert(!resource->CanActivate() && !resource->Activate(&replay));
            }
            capture.Replay();
            assert(HostCompletion::WaitStream(&replay, 2000) == RT_ERROR_NONE);
            assert(target == source);
            assert(f.driver.deviceAllocs == 2 && f.driver.hostAllocs == 2);
            assert(f.driver.deviceFrees == 0 && f.driver.hostFrees == 0);
            for (const auto& resource : graph.resources) {
                assert(resource->CanActivate());
            }
        }
        capture.tasks.clear();
    }
    assert(f.driver.allocations.empty());
    HostCompletion::ForgetStream(&replayA);
    HostCompletion::ForgetStream(&replayB);
}

void IndependentGraphsAndSmallNode()
{
    Fixture f;
    Stream first(&f.device), second(&f.device), replayA(&f.device), replayB(&f.device);
    std::vector<uint8_t> inA(785, 0x41), inB(529, 0x52), outA(inA.size()), outB(inB.size());
    std::array<uint8_t, 23> smallIn{}, smallOut{};
    smallIn.fill(0x67);
    std::unique_ptr<CaptureModel> a(new CaptureModel), b(new CaptureModel);
    assert(f.engine->PrepareCaptured(outA.data(), inA.data(), inA.size(), Direction::kH2D, &first, a.get()) == 0);
    assert(
        f.engine->PrepareCaptured(smallOut.data(), smallIn.data(), smallIn.size(), Direction::kD2H, &first, a.get()) ==
        0);
    assert(f.engine->PrepareCaptured(outB.data(), inB.data(), inB.size(), Direction::kD2H, &second, b.get()) == 0);
    for (const auto& resource : a->resources) {
        assert(resource->Activate(&replayA));
    }
    for (const auto& resource : b->resources) {
        assert(resource->Activate(&replayB));
    }
    std::thread deviceA([&] { first.Replay(); });
    second.Replay();
    deviceA.join();
    assert(HostCompletion::WaitStream(&replayA, 2000) == 0 && HostCompletion::WaitStream(&replayB, 2000) == 0);
    assert(outA == inA && outB == inB && smallOut == smallIn);
    first.tasks.clear();
    a.reset();
    assert(f.driver.deviceAllocs - f.driver.deviceFrees == 1 && f.driver.hostAllocs - f.driver.hostFrees == 1);
    inB.assign(inB.size(), 0x93);
    assert(b->resources.front()->Activate(&replayB));
    second.Replay();
    assert(HostCompletion::WaitStream(&replayB, 2000) == 0 && outB == inB);
    second.tasks.clear();
    b.reset();
    assert(f.driver.allocations.empty());
    HostCompletion::ForgetStream(&replayA);
    HostCompletion::ForgetStream(&replayB);
}

void FailedCaptureAndRetirement()
{
    for (bool stopped : {false, true}) {
        Fixture f;
        Stream capture(&f.device);
        std::vector<uint8_t> input(785, 0x43), output(input.size(), 0xCD);
        {
            CaptureModel graph;
            graph.executionStopped = stopped;
            f.api.failOperatorAfter = 1;
            assert(
                f.engine->PrepareCaptured(
                    output.data(), input.data(), input.size(), Direction::kH2D, &capture, &graph) ==
                RT_ERROR_SECURE_MEMCPY_UNAVAILABLE);
            assert(graph.resources.size() == 1 && !graph.resources.front()->CanActivate());
            assert(!graph.resources.front()->Activate(&capture));
            // A partially accepted wait has no paired operator; the failure must unblock it.
            capture.Run();
            assert(std::all_of(output.begin(), output.end(), [](uint8_t b) { return b == 0xCD; }));
            assert(f.driver.deviceFrees == 0 && f.driver.hostFrees == 0);
        }
        assert(f.driver.hostFrees == 1);
        assert(f.driver.deviceFrees == (stopped ? 1U : 0U));
    }
    // Graph destruction without any replay still releases its own retained allocations.
    Fixture f;
    Stream capture(&f.device);
    std::vector<uint8_t> input(785, 0x45), output(input.size(), 0xCD);
    {
        CaptureModel graph;
        assert(
            f.engine->PrepareCaptured(output.data(), input.data(), input.size(), Direction::kD2H, &capture, &graph) ==
            0);
        assert(!HostCompletion::Snapshot(&capture));
        capture.tasks.clear();
    }
    assert(f.driver.allocations.empty());
}

void CancelledReplay()
{
    for (auto direction : {Direction::kH2D, Direction::kD2H}) {
        for (bool stopped : {false, true}) {
            Fixture f;
            Stream capture(&f.device), replay(&f.device);
            std::vector<uint8_t> input(785, 0x32), output(input.size(), 0xCD);
            {
                CaptureModel graph;
                graph.executionStopped = stopped;
                assert(
                    f.engine->PrepareCaptured(output.data(), input.data(), input.size(), direction, &capture, &graph) ==
                    0);
                auto prefix = HostCompletion::Append(&replay);
                auto resource = graph.resources.front();
                assert(resource->Activate(&replay));
                resource->CancelReplay();
                prefix->Finish(RT_ERROR_NONE);
                assert(HostCompletion::WaitStream(&replay, 2000) == RT_ERROR_SECURE_MEMCPY_UNAVAILABLE);
                assert(!resource->CanActivate() && !resource->Activate(&replay));
                capture.Run(); // Abort must unblock every captured wait without touching business buffers.
                assert(std::all_of(output.begin(), output.end(), [](uint8_t b) { return b == 0xCD; }));
                assert(f.driver.deviceFrees == 0 && f.driver.hostFrees == 0);
            }
            assert(f.driver.hostFrees == 1 && f.driver.deviceFrees == (stopped ? 1U : 0U));
            HostCompletion::ForgetStream(&replay);
        }
    }
}

void CancelJoinsHostAccess()
{
    Fixture f;
    Stream capture(&f.device), replay(&f.device);
    std::vector<uint8_t> input(785, 0x32), output(input.size(), 0xCD);
    {
        CaptureModel graph;
        assert(
            f.engine->PrepareCaptured(output.data(), input.data(), input.size(), Direction::kD2H, &capture, &graph) ==
            0);
        auto prefix = HostCompletion::Append(&replay);
        f.driver.holdCipherReads.store(true);
        auto resource = graph.resources.front();
        assert(resource->Activate(&replay));
        std::thread device([&] { capture.Run(); });
        Until([&] { return f.driver.cipherReadWaiting.load(); });
        std::atomic<bool> started{false}, cancelled{false};
        std::thread cancel([&] {
            started.store(true);
            resource->CancelReplay();
            cancelled.store(true);
        });
        Until([&] { return started.load(); });
        std::this_thread::sleep_for(std::chrono::milliseconds(15));
        assert(!cancelled.load());
        f.driver.holdCipherReads.store(false);
        cancel.join();
        device.join();
        prefix->Finish(RT_ERROR_NONE);
        assert(HostCompletion::WaitStream(&replay, 2000) == RT_ERROR_SECURE_MEMCPY_UNAVAILABLE);
        assert(std::all_of(output.begin(), output.end(), [](uint8_t b) { return b == 0xCD; }));
        assert(f.driver.hostFrees == 0 && f.driver.deviceFrees == 0);
    }
    assert(f.driver.allocations.empty());
    HostCompletion::ForgetStream(&replay);
}

void AllocationAndTransportFailure()
{
    for (bool hostFailure : {false, true}) {
        Fixture f;
        Stream capture(&f.device);
        CaptureModel graph;
        std::vector<uint8_t> input(785, 0x43), output(input.size(), 0xCD);
        f.driver.failHost = hostFailure;
        f.driver.failDevice = !hostFailure;
        assert(
            f.engine->PrepareCaptured(output.data(), input.data(), input.size(), Direction::kH2D, &capture, &graph) ==
            RT_ERROR_MEMORY_ALLOCATION);
        assert(f.driver.allocations.empty() && graph.resources.empty() && capture.tasks.empty());
    }
    for (auto direction : {Direction::kH2D, Direction::kD2H}) {
        Fixture f;
        Stream capture(&f.device), replay(&f.device);
        std::vector<uint8_t> input(785, 0x43), output(input.size(), 0xCD);
        {
            CaptureModel graph;
            graph.executionStopped = false;
            assert(
                f.engine->PrepareCaptured(output.data(), input.data(), input.size(), direction, &capture, &graph) ==
                RT_ERROR_NONE);
            // Fail the control transport including abort publication: unknown Device progress
            // must never release captured targets or permit a new round/plaintext fallback.
            f.driver.failCopies.store(true);
            assert(graph.resources.front()->Activate(&replay));
            assert(HostCompletion::WaitStream(&replay, 2000) == RT_ERROR_SECURE_MEMCPY_UNAVAILABLE);
            assert(!graph.resources.front()->CanActivate());
            assert(!graph.resources.front()->Activate(&replay));
            assert(std::all_of(output.begin(), output.end(), [](uint8_t b) { return b == 0xCD; }));
            assert(f.driver.deviceFrees == 0 && f.driver.hostFrees == 0);
            capture.tasks.clear();
        }
        assert(f.driver.deviceFrees == 0 && f.driver.hostFrees == 1);
        HostCompletion::ForgetStream(&replay);
    }
}

void UnsupportedAndShutdown()
{
    Fixture f;
    Stream capture(&f.device);
    std::vector<uint8_t> input(785, 0x43), output(input.size(), 0xCD);
    {
        CaptureModel graph;
        graph.softwareSq = false;
        assert(
            f.engine->PrepareCaptured(output.data(), input.data(), input.size(), Direction::kH2D, &capture, &graph) ==
            RT_ERROR_FEATURE_NOT_SUPPORT);
        capture.capturing = true;
        assert(
            f.engine->CopySync(output.data(), input.data(), input.size(), Direction::kH2D, &capture) ==
            RT_ERROR_FEATURE_NOT_SUPPORT);
        assert(
            f.engine->CopyAsync(output.data(), input.data(), input.size(), Direction::kH2D, &capture) ==
            RT_ERROR_FEATURE_NOT_SUPPORT);
        capture.capturing = false;
        assert(graph.resources.empty() && capture.tasks.empty() && f.driver.allocations.empty());
    }
    {
        CaptureModel graph;
        assert(
            f.engine->PrepareCaptured(output.data(), input.data(), input.size(), Direction::kH2D, &capture, &graph) ==
            RT_ERROR_NONE);
        f.engine.reset(); // Graph destruction must not access the Engine's destroyed executor.
        assert(!graph.resources.front()->CanActivate() && !graph.resources.front()->Activate(&capture));
        capture.tasks.clear();
    }
    assert(f.driver.allocations.empty());
}
} // namespace
int main()
{
    setenv("ASCEND_SECURE_MEMCPY_KEY", "0000000000000000000000000000000000000000000000000000000000000000", 1);
    setenv("ASCEND_SECURE_MEMCPY_ASYNC_MAX_BYTES", "256", 1);
    setenv("ASCEND_SECURE_MEMCPY_SYNC_MAX_BYTES", "512", 1);
    setenv("ASCEND_SECURE_DMA_LOG", "off", 1);
    RetainedNodes();
    IndependentGraphsAndSmallNode();
    FailedCaptureAndRetirement();
    CancelledReplay();
    CancelJoinsHostAccess();
    AllocationAndTransportFailure();
    UnsupportedAndShutdown();
}
