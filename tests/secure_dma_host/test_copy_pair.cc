#include "memory/secure_dma/secure_dma_engine.h"
#include "memory/secure_dma/secure_dma_completion.h"
#include "memory/secure_dma/secure_dma_small_graph_protocol.h"
#include "memory/secure_dma/secure_dma_small_eager_protocol.h"
#include "api.hpp"
#include "stream.hpp"
#include "model/capture_model.hpp"
#include <array>
#include <atomic>
#include <cassert>
#include <chrono>
#include <cstdlib>
#include <thread>
#include <cstdio>
#include <sys/mman.h>
#include <unistd.h>
using namespace secure_dma;
using namespace secure_dma::small_graph;
using namespace cce::runtime;
template <class F>
void Until(F f)
{
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (!f()) {
        assert(std::chrono::steady_clock::now() < deadline);
        std::this_thread::yield();
    }
}
int main()
{
    setenv("ASCEND_SECURE_MEMCPY_KEY", "0000000000000000000000000000000000000000000000000000000000000000", 1);
    setenv("ASCEND_SECURE_DMA_LOG", "off", 1);
    Driver driver;
    Device device(driver, 0);
    Key key{};
    key.valid = 1;
    Api api(device, key);
    auto engine = Engine::Create(api, device);
    assert(engine);
    // Above the default limit, eager and capture both use the large pipeline; graph buffers persist.
    for (bool captured : {false, true}) {
        for (auto direction : {Direction::kH2D, Direction::kD2H}) {
            Stream stream(&device);
            CaptureModel graph;
            std::vector<uint8_t> input((16U << 20U) + 1U), output(input.size(), 0xA7);
            const auto hostAllocs = driver.hostAllocs, deviceAllocs = driver.deviceAllocs;
            const auto result =
                captured ?
                    engine->PrepareCaptured(output.data(), input.data(), input.size(), direction, &stream, &graph) :
                    engine->CopyAsync(output.data(), input.data(), input.size(), direction, &stream);
            if (captured) {
                assert(result == RT_ERROR_NONE && graph.resources.size() == 1);
                assert(driver.hostAllocs == hostAllocs + 1 && driver.deviceAllocs == deviceAllocs + 1);
                assert(stream.tasks.size() == 4U);
                assert(std::all_of(output.begin(), output.end(), [](uint8_t b) { return b == 0xA7; }));
                assert(graph.resources.front()->Activate(&stream));
                stream.Replay();
                assert(HostCompletion::WaitStream(&stream, 2000) == RT_ERROR_NONE && input == output);
                stream.tasks.clear();
                HostCompletion::ForgetStream(&stream);
            } else {
                assert(result == RT_ERROR_NONE && stream.tasks.size() == 4U);
                assert(stream.Synchronize() == RT_ERROR_NONE && input == output);
                HostCompletion::ForgetStream(&stream);
            }
        }
    }
    std::vector<uint8_t> source(131073, 37), devicePlain(source.size()), target(source.size());
    // RED regression: ordinary device compute must not fence Host AES/ciphertext preparation.
    {
        Stream stream(&device);
        std::atomic<bool> unblock{false};
        stream.tasks.push_back([&] { Until([&] { return unblock.load(); }); });
        assert(engine->CopyAsync(devicePlain.data(), source.data(), source.size(), Direction::kH2D, &stream) == 0);
        assert(stream.tasks.size() == 3);
        auto* ctrl = reinterpret_cast<EagerSmallDescriptor*>(api.anchors.back());
        Until([&] {
            std::lock_guard<std::mutex> lock(driver.mutex);
            return ctrl->stateAndResult == kSmallFull;
        });
        assert(!unblock.load());
        std::thread deviceThread([&] { stream.Run(); });
        unblock.store(true);
        deviceThread.join();
        assert(HostCompletion::WaitStream(&stream, 2000) == RT_ERROR_NONE);
        assert(source == devicePlain);
        HostCompletion::ForgetStream(&stream);
    }
    // Full-size packets remain whole beyond the former small-copy boundary, including graph replay.
    for (bool captured : {false, true}) {
        for (auto direction : {Direction::kH2D, Direction::kD2H}) {
            Stream stream(&device);
            CaptureModel graph;
            std::vector<uint8_t> input(16U << 20U), output(input.size());
            if (captured) {
                assert(
                    engine->PrepareCaptured(output.data(), input.data(), input.size(), direction, &stream, &graph) ==
                    0);
            }
            for (unsigned round = 0; round < (captured ? 2U : 1U); ++round) {
                for (std::size_t i = 0; i < input.size(); ++i) {
                    input[i] = static_cast<uint8_t>(i * 131U + (i >> 12U) + round * 17U);
                }
                std::fill(output.begin(), output.end(), 0xCE);
                if (captured) {
                    for (const auto& resource : graph.resources) {
                        assert(resource->Activate(&stream));
                    }
                } else {
                    assert(engine->CopyAsync(output.data(), input.data(), input.size(), direction, &stream) == 0);
                }
                if (captured) {
                    const auto* ctrl = reinterpret_cast<const SmallGraphDescriptor*>(api.anchors.back());
                    assert(ctrl->magic == kSmallGraphMagic && ctrl->totalLength == input.size());
                } else {
                    const auto* eager = reinterpret_cast<const EagerSmallDescriptor*>(api.anchors.back());
                    assert(eager->magic == kSmallEagerMagic && eager->totalLength == input.size());
                }
                assert(stream.tasks.size() == 2U);
                if (captured) {
                    stream.Replay();
                } else {
                    stream.Run();
                }
                assert(HostCompletion::WaitStream(&stream, 2000) == RT_ERROR_NONE);
                assert(input == output);
                assert(api.executedProtocols.back() == (captured ? kSmallGraphMagic : kSmallEagerMagic));
            }
            HostCompletion::ForgetStream(&stream);
        }
    }
    // Two independent ready inputs must both reach FULL before the first Device consumption.
    for (bool captured : {false, true}) {
        Stream stream(&device);
        CaptureModel graph;
        int event;
        std::array<uint8_t, 512> firstSource{}, secondSource{}, firstDest{}, secondDest{};
        firstSource.fill(0x31);
        secondSource.fill(0x72);
        std::atomic<bool> blocked{false}, release{false};
        stream.tasks.push_back([&] {
            blocked.store(true);
            Until([&] { return release.load(); });
        });
        for (unsigned i = 0; i < 2; ++i) {
            void* dst = i == 0 ? firstDest.data() : secondDest.data();
            const void* src = i == 0 ? firstSource.data() : secondSource.data();
            assert(
                (captured ? engine->PrepareCaptured(dst, src, firstSource.size(), Direction::kH2D, &stream, &graph) :
                            engine->CopyAsync(dst, src, firstSource.size(), Direction::kH2D, &stream)) == 0);
        }
        const auto firstAddress = api.anchors[api.anchors.size() - 2];
        const auto secondAddress = api.anchors.back();
        if (captured) {
            for (const auto& resource : graph.resources) {
                assert(resource->Activate(&stream));
            }
        }
        std::thread deviceThread([&] { stream.Replay(); });
        Until([&] { return blocked.load(); });
        bool bothReady = false;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(100);
        while (!bothReady && std::chrono::steady_clock::now() < deadline) {
            {
                std::lock_guard<std::mutex> lock(driver.mutex);
                if (captured) {
                    const auto* firstCtrl = reinterpret_cast<const SmallGraphDescriptor*>(firstAddress);
                    const auto* secondCtrl = reinterpret_cast<const SmallGraphDescriptor*>(secondAddress);
                    bothReady = firstCtrl->state == kCopyReady && secondCtrl->state == kCopyReady &&
                                firstCtrl->status == kStatusOk && secondCtrl->status == kStatusOk;
                } else {
                    const auto* first = reinterpret_cast<const EagerSmallDescriptor*>(firstAddress);
                    const auto* second = reinterpret_cast<const EagerSmallDescriptor*>(secondAddress);
                    bothReady = first->stateAndResult == kSmallFull && second->stateAndResult == kSmallFull &&
                                first->abortStatus == 0 && second->abortStatus == 0;
                }
            }
            std::this_thread::yield();
        }
        assert(bothReady && !release.load());
        assert(HostCompletion::Record(&event, &stream) == 0);
        assert(HostCompletion::QueryStream(&stream) == RT_ERROR_STREAM_NOT_COMPLETE);
        assert(HostCompletion::QueryEvent(&event) == RT_ERROR_EVENT_NOT_COMPLETE);
        release.store(true);
        deviceThread.join();
        assert(HostCompletion::WaitStream(&stream, 2000) == 0);
        assert(firstSource == firstDest && secondSource == secondDest);
        HostCompletion::ForgetEvent(&event);
        HostCompletion::ForgetStream(&stream);
    }
    // Device completion alone is insufficient: late ciphertext drain holds stream AND event prefix.
    {
        Stream stream(&device), next(&device);
        int event;
        driver.holdCipherReads = true;
        assert(engine->CopyAsync(target.data(), devicePlain.data(), target.size(), Direction::kD2H, &stream) == 0);
        HostCompletion::Record(&event, &stream);
        stream.Run();
        Until([&] { return driver.cipherReadWaiting.load(); });
        assert(HostCompletion::QueryStream(&stream) == RT_ERROR_STREAM_NOT_COMPLETE);
        assert(HostCompletion::QueryEvent(&event) == RT_ERROR_EVENT_NOT_COMPLETE);
        HostCompletion::Depend(&next, &event); // must return while source is still pending
        assert(HostCompletion::QueryStream(&next) == RT_ERROR_STREAM_NOT_COMPLETE);
        std::vector<uint8_t> forwarded(target.size());
        assert(engine->CopyAsync(forwarded.data(), target.data(), target.size(), Direction::kH2D, &next) == 0);
        auto* dependent = reinterpret_cast<EagerSmallDescriptor*>(api.anchors.back());
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
        {
            std::lock_guard<std::mutex> lock(driver.mutex);
            assert(dependent->stateAndResult == kSmallEmpty && dependent->abortStatus == kStatusOk);
        }
        assert(HostCompletion::QueryEvent(&event) == RT_ERROR_EVENT_NOT_COMPLETE);
        driver.holdCipherReads = false;
        next.Run();
        assert(HostCompletion::WaitStream(&next, 2000) == 0 && target == source && forwarded == source);
        HostCompletion::ForgetEvent(&event);
        HostCompletion::ForgetStream(&stream);
        HostCompletion::ForgetStream(&next);
    }
    // Serialized captures keep every address and allocation; Host input is fresh on each activation.
    {
        Stream stream(&device);
        CaptureModel graph;
        assert(
            engine->PrepareCaptured(
                devicePlain.data(), source.data(), source.size(), Direction::kH2D, &stream, &graph) == 0);
        assert(
            engine->PrepareCaptured(
                target.data(), devicePlain.data(), target.size(), Direction::kD2H, &stream, &graph) == 0);
        auto* h2d = reinterpret_cast<SmallGraphDescriptor*>(api.anchors[api.anchors.size() - 2]);
        auto* d2h = reinterpret_cast<SmallGraphDescriptor*>(api.anchors.back());
        assert(h2d != d2h && stream.tasks.size() == 4);
        const auto hostAllocs = driver.hostAllocs, deviceAllocs = driver.deviceAllocs;
        std::array<uint8_t, kNonceBytes> previousH{}, previousD{};
        for (unsigned round = 0; round < 30; ++round) {
            std::fill(source.begin(), source.end(), static_cast<uint8_t>(round));
            for (const auto& resource : graph.resources) {
                assert(resource->Activate(&stream));
            }
            stream.Replay();
            assert(HostCompletion::WaitStream(&stream, 2000) == 0);
            assert(target == source && devicePlain == source);
            assert(driver.hostAllocs == hostAllocs && driver.deviceAllocs == deviceAllocs);
            std::array<uint8_t, kNonceBytes> currentH{}, currentD{};
            const auto* h2dNonce = reinterpret_cast<const SlotHeader*>(h2d->deviceSlotAddr + 24U)->nonce;
            std::copy(h2dNonce, h2dNonce + kNonceBytes, currentH.begin());
            std::copy(d2h->nonce, d2h->nonce + kNonceBytes, currentD.begin());
            assert(h2d->round == round + 2U && d2h->round == round + 2U);
            assert(currentH != previousH && currentD != previousD);
            previousH = currentH;
            previousD = currentD;
        }
        HostCompletion::ForgetStream(&stream);
    }
    // Fail closed before any submission for overflowing address ranges and Host callback producers.
    {
        Stream stream(&device);
        auto before = api.anchors.size();
        assert(
            engine->CopyAsync(
                target.data(), reinterpret_cast<const void*>(UINTPTR_MAX - 31), 64, Direction::kH2D, &stream) != 0);
        HostCompletion::MarkHostProducer(&stream);
        assert(engine->CopyAsync(target.data(), source.data(), source.size(), Direction::kH2D, &stream) != 0);
        assert(api.anchors.size() == before && stream.tasks.empty());
        HostCompletion::ForgetStream(&stream);
    }
    // A held application Host producer must remain a refusal boundary after two ordinary event hops.
    {
        Stream producer(&device), forwarded(&device), consumer(&device), captureStream(&device);
        int event, forwardedEvent;
        std::atomic<bool> entered{false}, release{false};
        std::vector<uint8_t> produced(512, 0), destination(produced.size());
        producer.tasks.push_back([&] {
            entered.store(true);
            Until([&] { return release.load(); });
            std::fill(produced.begin(), produced.end(), 0x63);
        });
        assert(HostCompletion::MarkHostProducer(&producer) == RT_ERROR_NONE);
        std::thread callback([&] { producer.Run(); });
        Until([&] { return entered.load(); });
        assert(HostCompletion::Record(&event, &producer) == RT_ERROR_NONE);
        assert(HostCompletion::Depend(&forwarded, &event) == RT_ERROR_NONE);
        assert(HostCompletion::Record(&forwardedEvent, &forwarded) == RT_ERROR_NONE);
        assert(HostCompletion::Depend(&consumer, &forwardedEvent) == RT_ERROR_NONE);
        const auto waits = api.waitSubmissions, allocations = driver.deviceAllocs;
        assert(
            engine->CopyAsync(destination.data(), produced.data(), produced.size(), Direction::kH2D, &consumer) ==
            RT_ERROR_SECURE_MEMCPY_UNAVAILABLE);
        assert(!release.load() && api.waitSubmissions == waits && driver.deviceAllocs == allocations);
        CaptureModel graph;
        assert(
            engine->PrepareCaptured(
                destination.data(), produced.data(), produced.size(), Direction::kH2D, &captureStream, &graph) ==
            RT_ERROR_NONE);
        assert(!graph.resources[0]->Activate(&consumer)); // the replay stream inherits the same refusal
        release.store(true);
        callback.join();
        assert(produced.front() == 0x63);
        for (const void* value : {&producer, &forwarded, &consumer, &captureStream}) {
            HostCompletion::ForgetStream(value);
        }
        HostCompletion::ForgetEvent(&event);
        HostCompletion::ForgetEvent(&forwardedEvent);
    }
    engine->Shutdown();
    // Three independent Context keys across two Device services, with interleaved graph replays.
    {
        Driver sharedDriver;
        Device first(sharedDriver, 1), second(sharedDriver, 2);
        std::vector<std::unique_ptr<Api>> apis;
        std::vector<std::shared_ptr<Engine>> engines;
        std::vector<std::unique_ptr<Stream>> streams;
        std::vector<std::unique_ptr<CaptureModel>> graphs;
        std::array<std::vector<uint8_t>, 3> inputs, outputs;
        for (unsigned i = 0; i < 3; ++i) {
            Key contextKey{};
            contextKey.valid = 1;
            char keyText[65]{};
            for (unsigned j = 0; j < 32; ++j) {
                contextKey.bytes[j] = static_cast<uint8_t>(i + 1);
                std::snprintf(keyText + 2 * j, 3, "%02x", i + 1);
            }
            setenv("ASCEND_SECURE_MEMCPY_KEY", keyText, 1);
            auto& card = i == 2 ? second : first;
            apis.emplace_back(new Api(card, contextKey));
            engines.push_back(Engine::Create(*apis.back(), card));
            streams.emplace_back(new Stream(&card));
            graphs.emplace_back(new CaptureModel);
            inputs[i].resize(70001, static_cast<uint8_t>(i + 11));
            outputs[i].resize(inputs[i].size());
            assert(
                engines[i]->PrepareCaptured(
                    outputs[i].data(), inputs[i].data(), inputs[i].size(), Direction::kH2D, streams[i].get(),
                    graphs[i].get()) == 0);
        }
        for (unsigned round = 0; round < 8; ++round) {
            for (unsigned i = 0; i < 3; ++i) {
                inputs[i][0] = static_cast<uint8_t>(round + i);
                assert(graphs[i]->resources[0]->Activate(streams[i].get()));
            }
            std::thread a([&] { streams[2]->Replay(); });
            std::thread b([&] { streams[0]->Replay(); });
            streams[1]->Replay();
            a.join();
            b.join();
            for (unsigned i = 0; i < 3; ++i) {
                assert(HostCompletion::WaitStream(streams[i].get(), 2000) == 0);
                assert(inputs[i] == outputs[i]);
            }
        }
        assert(sharedDriver.hostAllocs == 3 && sharedDriver.deviceAllocs == 3);
        graphs.clear();
        for (auto& stream : streams) {
            HostCompletion::ForgetStream(stream.get());
        }
        for (auto& e : engines) {
            e->Shutdown();
        }
        assert(sharedDriver.allocations.empty());
    }
    setenv("ASCEND_SECURE_MEMCPY_KEY", "0000000000000000000000000000000000000000000000000000000000000000", 1);
    // Each admission/submission failure is exercised on the eager-small route itself.
    for (unsigned phase = 0; phase < 4; ++phase) {
        Driver failingDriver;
        Device card(failingDriver, 3);
        Api failingApi(card, key);
        auto failingEngine = Engine::Create(failingApi, card);
        Stream stream(&card);
        failingDriver.failHost = phase == 0;
        failingDriver.failDevice = phase == 1;
        failingApi.failValueWait = phase == 2;
        failingApi.failOperator = phase == 3;
        assert(failingEngine->CopyAsync(target.data(), source.data(), source.size(), Direction::kH2D, &stream) != 0);
        if (phase >= 2) {
            assert(HostCompletion::QueryStream(&stream) != RT_ERROR_NONE);
        }
        failingEngine->Shutdown();
        HostCompletion::ForgetStream(&stream);
        assert(failingDriver.hostAllocs == failingDriver.hostFrees);
        if (phase < 2) {
            assert(failingDriver.allocations.empty());
        }
    }
    // Internal ciphertext transport failure remains observable and never falls through to plaintext DMA.
    {
        Driver errorDriver;
        Device card(errorDriver, 6);
        Api errorApi(card, key);
        auto errorEngine = Engine::Create(errorApi, card);
        Stream stream(&card);
        auto gate = HostCompletion::Append(&stream);
        assert(errorEngine->CopyAsync(target.data(), source.data(), source.size(), Direction::kH2D, &stream) == 0);
        errorDriver.failCopies = true;
        gate->Finish(RT_ERROR_NONE);
        assert(HostCompletion::WaitStream(&stream, 2000) == RT_ERROR_SECURE_MEMCPY_UNAVAILABLE);
        errorEngine->Shutdown();
        HostCompletion::ForgetStream(&stream);
        assert(errorDriver.hostAllocs == errorDriver.hostFrees);
    }
    // Device terminal errors propagate to observed completion, without touching the D2H destination.
    {
        Driver errorDriver;
        Device card(errorDriver, 4);
        Api errorApi(card, key);
        errorApi.key.valid = 0;
        auto errorEngine = Engine::Create(errorApi, card);
        Stream stream(&card);
        std::fill(target.begin(), target.end(), 0xAD);
        assert(errorEngine->CopyAsync(target.data(), source.data(), source.size(), Direction::kD2H, &stream) == 0);
        stream.Run();
        assert(HostCompletion::WaitStream(&stream, 2000) == RT_ERROR_SECURE_MEMCPY_UNAVAILABLE);
        assert(target.front() == 0xAD && target.back() == 0xAD);
        errorEngine->Shutdown();
        HostCompletion::ForgetStream(&stream);
    }
    // Teardown must stop business-memory accesses even when native work has not run yet.
    for (unsigned capture = 0; capture < 2; ++capture) {
        Driver cancelDriver;
        Device card(cancelDriver, 5);
        Api cancelApi(card, key);
        auto cancelEngine = Engine::Create(cancelApi, card);
        Stream stream(&card);
        const auto page = static_cast<size_t>(sysconf(_SC_PAGESIZE));
        void* host = mmap(nullptr, page, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
        assert(host != MAP_FAILED);
        std::vector<uint8_t> deviceInput(page, 99);
        if (capture) {
            std::unique_ptr<CaptureModel> graph(new CaptureModel);
            graph->executionStopped = false;
            assert(
                cancelEngine->PrepareCaptured(host, deviceInput.data(), page, Direction::kD2H, &stream, graph.get()) ==
                0);
            assert(graph->resources[0]->Activate(&stream));
            assert(!graph->resources[0]->CanActivate());
            graph.reset();
        } else {
            assert(cancelEngine->CopyAsync(host, deviceInput.data(), page, Direction::kD2H, &stream) == 0);
            cancelEngine->Shutdown();
        }
        assert(mprotect(host, page, PROT_NONE) == 0); // any late Host plaintext write now faults
        stream.Run();
        assert(HostCompletion::QueryStream(&stream) == RT_ERROR_SECURE_MEMCPY_UNAVAILABLE);
        cancelEngine->Shutdown();
        HostCompletion::ForgetStream(&stream);
        assert(munmap(host, page) == 0);
        assert(cancelDriver.hostAllocs == cancelDriver.hostFrees);
    }
}
