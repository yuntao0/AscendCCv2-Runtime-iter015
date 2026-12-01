#include "worker_crypto_gate.hpp"
#include "memory/secure_dma/secure_dma_engine.h"
#include "memory/secure_dma/secure_dma_completion.h"
#include "memory/secure_dma/secure_dma_large_protocol.h"
#include "api.hpp"
#include "model/capture_model.hpp"
#include <array>
#include <atomic>
#include <cassert>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <functional>
#include <map>
#include <set>
#include <thread>
#include <vector>
using namespace secure_dma;
using namespace cce::runtime;
namespace {
constexpr size_t kSlice = 256;
struct Gate {
    const uintptr_t begin;
    const size_t bytes;
    std::mutex mutex;
    std::condition_variable changed;
    std::map<size_t, std::thread::id> entered;
    std::set<size_t> allowed, completed;
    bool open = false;
    size_t fail = SIZE_MAX;
    Gate(const void* plain, size_t length) : begin(reinterpret_cast<uintptr_t>(plain)), bytes(length) {}
    size_t Before(const void* plain, size_t length)
    {
        const auto address = reinterpret_cast<uintptr_t>(plain);
        assert(address >= begin && address - begin < bytes);
        const auto offset = address - begin;
        assert(offset % kSlice == 0 && length == std::min(kSlice, bytes - offset));
        const auto slice = offset / kSlice;
        std::unique_lock<std::mutex> lock(mutex);
        assert(entered.emplace(slice, std::this_thread::get_id()).second); // No duplicate claims.
        changed.notify_all();
        changed.wait(lock, [&] { return open || allowed.count(slice); });
        return slice;
    }
    void After(size_t slice)
    {
        const std::lock_guard<std::mutex> lock(mutex);
        assert(completed.insert(slice).second);
        changed.notify_all();
    }
    void WaitEntered(size_t count)
    {
        std::unique_lock<std::mutex> lock(mutex);
        const bool ready = changed.wait_for(lock, std::chrono::seconds(2), [&] { return entered.size() >= count; });
        assert(ready && "independent crypto slices must run concurrently");
    }
    void WaitCompleted(size_t slice)
    {
        std::unique_lock<std::mutex> lock(mutex);
        assert(changed.wait_for(lock, std::chrono::seconds(2), [&] { return completed.count(slice); }));
    }
    void Release(size_t slice)
    {
        const std::lock_guard<std::mutex> lock(mutex);
        allowed.insert(slice);
        changed.notify_all();
    }
    void ReleaseAll()
    {
        const std::lock_guard<std::mutex> lock(mutex);
        open = true;
        changed.notify_all();
    }
    std::set<std::thread::id> Threads()
    {
        const std::lock_guard<std::mutex> lock(mutex);
        std::set<std::thread::id> ids;
        for (const auto& entry : entered) {
            ids.insert(entry.second);
        }
        return ids;
    }
};
std::atomic<Gate*> gate{nullptr};
template <class Check>
void Until(Check check)
{
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (!check()) {
        assert(std::chrono::steady_clock::now() < deadline);
        std::this_thread::yield();
    }
}
Key ValidKey()
{
    Key key{};
    key.valid = 1;
    return key;
}
struct Fixture {
    Driver driver;
    Device device{driver, 0};
    Api api{device, ValidKey()};
    std::shared_ptr<Engine> engine = Engine::Create(api, device);
    Fixture() { assert(engine); }
};
void Pattern(std::vector<uint8_t>& input)
{
    for (size_t i = 0; i < input.size(); ++i) {
        input[i] = uint8_t(i * 131U + i / kSlice);
    }
}
void Settings()
{
    Driver driver;
    Device device(driver, 0);
    Api api(device, ValidKey());
    for (const char* value :
         {"0", "", "-1", "+2", " 2", "2 ", "1.5", "two", "18446744073709551616", "18446744073709551615",
          "18446744073709551614"}) {
        setenv("ASCEND_SECURE_DMA_WORKERS", value, 1);
        assert(!Engine::Create(api, device) && "invalid worker settings must refuse secure engine creation");
        assert(api.anchors.empty() && driver.hostAllocs == 0 && driver.deviceAllocs == 0);
    }
    for (const char* value : {"1", "2", "4"}) {
        setenv("ASCEND_SECURE_DMA_WORKERS", value, 1);
        auto first = Engine::Create(api, device);
        assert(first);
        setenv("ASCEND_SECURE_DMA_WORKERS", "bad", 1);
        auto sameDevice = Engine::Create(api, device);
        assert(sameDevice); // Frozen existing service.
        Device other(driver, 1);
        Api otherApi(other, ValidKey());
        assert(!Engine::Create(otherApi, other));
        first.reset();
        assert(Engine::Create(api, device)); // The second Engine still keeps the shared service alive.
        sameDevice.reset();
        assert(!Engine::Create(api, device)); // Last owner gone: a new service reads its own configuration.
    }
    unsetenv("ASCEND_SECURE_DMA_WORKERS");
    assert(Engine::Create(api, device));
}
void ParallelH2D()
{
    unsetenv("ASCEND_SECURE_DMA_WORKERS");
    Fixture f;
    Stream stream(&f.device);
    std::vector<uint8_t> input(6 * kSlice + 17), output(input.size(), 0xCE);
    Pattern(input);
    Gate held(input.data(), input.size());
    gate.store(&held);
    assert(f.engine->CopyAsync(output.data(), input.data(), input.size(), Direction::kH2D, &stream) == 0);
    held.WaitEntered(2);
    assert(held.Threads().size() == 2);
    // Complete slice 1 before 0. It must not be uploaded ahead of the missing prefix.
    held.Release(1);
    held.WaitEntered(3);
    {
        const std::lock_guard<std::mutex> lock(f.driver.mutex);
        assert(f.driver.wirePayloads.empty());
    }
    assert(HostCompletion::QueryStream(&stream) == RT_ERROR_STREAM_NOT_COMPLETE);
    held.Release(0);
    held.WaitEntered(4);
    Until([&] {
        const std::lock_guard<std::mutex> lock(f.driver.mutex);
        return f.driver.wirePayloads.size() == 2;
    });
    // Two slots are still owned by the Device. Prepare slice 2, then saturate both compute workers
    // with slices 3 and 4. Only now retire slot A: transport must upload 2 without a free compute worker.
    held.Release(2);
    held.WaitEntered(5);
    assert(held.Threads().size() == 2);
    stream.tasks[0]();
    stream.tasks[1]();
    stream.tasks.erase(stream.tasks.begin(), stream.tasks.begin() + 2);
    Until([&] {
        const std::lock_guard<std::mutex> lock(f.driver.mutex);
        return f.driver.wirePayloads.size() == 3;
    });
    {
        const auto compute = held.Threads();
        const std::lock_guard<std::mutex> lock(f.driver.mutex);
        auto transports = f.driver.copyThreads[0];
        transports.erase(std::this_thread::get_id());
        assert(transports.size() == 1 && !compute.count(*transports.begin()));
    }
    assert(HostCompletion::QueryStream(&stream) == RT_ERROR_STREAM_NOT_COMPLETE);
    held.ReleaseAll();
    stream.Run();
    assert(HostCompletion::WaitStream(&stream, 2000) == 0 && output == input);
    f.engine.reset();
    gate.store(nullptr);
    assert(held.entered.size() == 7 && held.completed.size() == 7 && f.driver.allocations.empty());
    HostCompletion::ForgetStream(&stream);
}
void ParallelD2H(bool cancel)
{
    Fixture f;
    Stream stream(&f.device);
    std::vector<uint8_t> input(6 * kSlice + 17), output(input.size(), 0xCE);
    Pattern(input);
    Gate held(output.data(), output.size());
    gate.store(&held);
    assert(f.engine->CopyAsync(output.data(), input.data(), input.size(), Direction::kD2H, &stream) == 0);
    auto completion = HostCompletion::Snapshot(&stream);
    std::thread device([&] { stream.Run(); });
    held.WaitEntered(2);
    assert(held.Threads().size() == 2);
    Until([&] {
        const std::lock_guard<std::mutex> lock(f.driver.mutex);
        return f.driver.wirePayloads.size() == 4;
    });
    // All four Host frames are occupied. Polling a fifth Device result cannot make progress
    // and would turn transport into an unbounded busy loop while crypto owns both workers.
    size_t pollsAtCapacity = 0;
    {
        const std::lock_guard<std::mutex> lock(f.driver.mutex);
        pollsAtCapacity = std::count_if(f.driver.transfers.begin(), f.driver.transfers.end(), [](const Driver::TransferRecord& record) {
            return record.category == Driver::TransferCategory::kCompletion;
        });
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
    {
        const std::lock_guard<std::mutex> lock(f.driver.mutex);
        const auto polls = std::count_if(f.driver.transfers.begin(), f.driver.transfers.end(), [](const Driver::TransferRecord& record) {
            return record.category == Driver::TransferCategory::kCompletion;
        });
        assert(static_cast<size_t>(polls) == pollsAtCapacity);
    }
    assert(HostCompletion::QueryStream(&stream) == RT_ERROR_STREAM_NOT_COMPLETE);
    if (cancel) {
        std::atomic<bool> entered{false}, returned{false};
        std::thread close([&] {
            entered.store(true);
            f.engine->Shutdown();
            returned.store(true);
        });
        Until([&] { return entered.load(); });
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
        assert(!returned.load());
        held.Release(1);
        held.WaitCompleted(1);
        assert(!returned.load()); // A second independently running Host access is still active.
        held.Release(0);
        close.join();
        device.join();
        assert(completion->Query() == RT_ERROR_SECURE_MEMCPY_UNAVAILABLE);
        assert(held.entered.size() == 2 && held.completed.size() == 2);
        assert(f.driver.hostAllocs == f.driver.hostFrees && f.driver.deviceFrees == 0);
    } else {
        held.Release(1);
        held.WaitEntered(3);
        assert(std::equal(output.begin() + kSlice, output.begin() + 2 * kSlice, input.begin() + kSlice));
        assert(std::all_of(output.begin(), output.begin() + kSlice, [](uint8_t b) { return b == 0xCE; }));
        assert(completion->Query() == RT_ERROR_STREAM_NOT_COMPLETE);
        held.ReleaseAll();
        device.join();
        assert(HostCompletion::WaitStream(&stream, 2000) == 0 && output == input);
        assert(f.driver.allocations.empty());
    }
    f.engine.reset();
    gate.store(nullptr);
    HostCompletion::ForgetStream(&stream);
}
void ConfiguredWorkersAndDeviceSharing()
{
    // A Context-local pool, a hardcoded count or rereading the environment for an already-live
    // Device would let too many/few independent slices enter this gate.
    for (const size_t workers : {1U, 3U, 6U}) {
        setenv("ASCEND_SECURE_DMA_WORKERS", std::to_string(workers).c_str(), 1);
        Fixture f;
        Stream a(&f.device), b(&f.device);
        setenv("ASCEND_SECURE_DMA_WORKERS", "1", 1);
        auto second = Engine::Create(f.api, f.device);
        assert(second);
        Device other(f.driver, 1);
        Api otherApi(other, ValidKey());
        Stream c(&other);
        auto otherEngine = Engine::Create(otherApi, other);
        assert(otherEngine);
        constexpr size_t perRequest = 6 * kSlice;
        std::vector<uint8_t> input(3 * perRequest), output(input.size(), 0xCE);
        Pattern(input);
        Gate held(input.data(), input.size());
        gate.store(&held);
        assert(f.engine->CopyAsync(output.data(), input.data(), perRequest, Direction::kH2D, &a) == 0);
        held.WaitEntered(std::min<size_t>(workers, 4));
        {
            const std::lock_guard<std::mutex> lock(f.driver.mutex);
            assert(f.driver.hostAllocs == 1 && f.driver.deviceAllocs == 1);
        }
        assert(
            second->CopyAsync(output.data() + perRequest, input.data() + perRequest, perRequest, Direction::kH2D, &b) ==
            0);
        held.WaitEntered(workers);
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        {
            const std::lock_guard<std::mutex> lock(held.mutex);
            assert(held.entered.size() == workers);
        }
        assert(held.Threads().size() == workers);
        assert(
            otherEngine->CopyAsync(
                output.data() + 2 * perRequest, input.data() + 2 * perRequest, perRequest, Direction::kH2D, &c) == 0);
        held.WaitEntered(workers + 1);
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        {
            const std::lock_guard<std::mutex> lock(held.mutex);
            assert(held.entered.size() == workers + 1);
        }
        assert(held.Threads().size() == workers + 1);
        held.ReleaseAll();
        std::thread deviceA([&] { a.Run(); });
        std::thread deviceB([&] { b.Run(); });
        c.Run();
        deviceA.join();
        deviceB.join();
        assert(
            HostCompletion::WaitStream(&a, 2000) == 0 && HostCompletion::WaitStream(&b, 2000) == 0 &&
            HostCompletion::WaitStream(&c, 2000) == 0 && input == output);
        second.reset();
        f.engine.reset();
        otherEngine.reset();
        gate.store(nullptr);
        assert(f.driver.allocations.empty());
        HostCompletion::ForgetStream(&a);
        HostCompletion::ForgetStream(&b);
        HostCompletion::ForgetStream(&c);
    }
    unsetenv("ASCEND_SECURE_DMA_WORKERS");
}
void CryptoFailureWaitsForOtherWorkers()
{
    for (auto direction : {Direction::kH2D, Direction::kD2H}) {
        Fixture f;
        Stream stream(&f.device);
        std::vector<uint8_t> input(3 * kSlice + 17), output(input.size(), 0xCE);
        Pattern(input);
        Gate held(direction == Direction::kH2D ? input.data() : output.data(), input.size());
        held.fail = 1;
        gate.store(&held);
        assert(f.engine->CopyAsync(output.data(), input.data(), input.size(), direction, &stream) == 0);
        std::thread device([&] { stream.Run(); });
        held.WaitEntered(2);
        held.Release(1);
        held.WaitCompleted(1);
        // Failure of one slice cannot finish/free a request while another worker owns Host memory.
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
        assert(HostCompletion::QueryStream(&stream) == RT_ERROR_STREAM_NOT_COMPLETE);
        {
            const std::lock_guard<std::mutex> lock(f.driver.mutex);
            assert(f.driver.hostFrees == 0);
        }
        held.Release(0);
        device.join();
        assert(HostCompletion::WaitStream(&stream, 2000) == RT_ERROR_SECURE_MEMCPY_UNAVAILABLE);
        f.engine.reset();
        gate.store(nullptr);
        assert(held.entered.size() == 2 && held.completed.size() == 2);
        assert(f.driver.hostAllocs == f.driver.hostFrees && f.driver.deviceFrees == 0);
        HostCompletion::ForgetStream(&stream);
    }
}
void CapturedParallelRounds()
{
    for (auto direction : {Direction::kH2D, Direction::kD2H}) {
        Fixture f;
        Stream capture(&f.device), replay(&f.device);
        CaptureModel graph;
        std::vector<uint8_t> input(4 * kSlice + 17), output(input.size(), 0xCE);
        assert(f.engine->PrepareCaptured(output.data(), input.data(), input.size(), direction, &capture, &graph) == 0);
        auto resource = graph.resources.front();
        for (unsigned round = 0; round < 4; ++round) {
            for (size_t i = 0; i < input.size(); ++i) {
                input[i] = uint8_t(i * 31 + round * 17);
            }
            std::fill(output.begin(), output.end(), 0xCE);
            Gate held(direction == Direction::kH2D ? input.data() : output.data(), input.size());
            gate.store(&held);
            assert(resource->CanActivate() && resource->Activate(&replay));
            std::thread device([&] { capture.Replay(); });
            held.WaitEntered(2);
            assert(held.Threads().size() == 2);
            assert(!resource->CanActivate() && !resource->Activate(&replay));
            held.Release(1);
            held.WaitEntered(3);
            assert(HostCompletion::QueryStream(&replay) == RT_ERROR_STREAM_NOT_COMPLETE);
            held.ReleaseAll();
            device.join();
            assert(HostCompletion::WaitStream(&replay, 2000) == 0 && output == input);
            gate.store(nullptr);
            assert(held.entered.size() == 5 && held.completed.size() == 5 && resource->CanActivate());
            assert(
                f.driver.deviceAllocs == 1 && f.driver.hostAllocs == 1 && f.driver.deviceFrees == 0 &&
                f.driver.hostFrees == 0);
        }
        // Cancel a replay with two Host crypto accesses active. Neither captured buffers nor a
        // fresh replay may be admitted until they stop; a failed node remains non-replayable.
        Gate held(direction == Direction::kH2D ? input.data() : output.data(), input.size());
        gate.store(&held);
        assert(resource->Activate(&replay));
        std::thread device([&] { capture.Replay(); });
        held.WaitEntered(2);
        std::atomic<bool> cancelling{false}, returned{false};
        std::thread cancel([&] {
            cancelling.store(true);
            resource->CancelReplay();
            returned.store(true);
        });
        Until([&] { return cancelling.load(); });
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
        assert(!returned.load());
        held.Release(1);
        held.WaitCompleted(1);
        assert(!returned.load());
        held.Release(0);
        cancel.join();
        device.join();
        assert(HostCompletion::QueryStream(&replay) == RT_ERROR_SECURE_MEMCPY_UNAVAILABLE);
        assert(!resource->CanActivate() && !resource->Activate(&replay));
        assert(f.driver.hostFrees == 0 && f.driver.deviceFrees == 0);
        capture.tasks.clear();
        resource->ReleaseCapture(true);
        graph.resources.clear();
        resource.reset();
        f.engine.reset();
        gate.store(nullptr);
        assert(f.driver.allocations.empty());
        HostCompletion::ForgetStream(&replay);
    }
}
} // namespace
namespace secure_dma {
std::int32_t GatedFrameSeal(
    const Key& key, NonceSource& nonces, const void* plain, std::size_t length, void* slot, std::size_t capacity,
    std::uint64_t tag, std::uint64_t round, Direction direction)
{
    auto* held = gate.load();
    if (!held) {
        return large::FrameSeal(key, nonces, plain, length, slot, capacity, tag, round, direction);
    }
    const auto slice = held->Before(plain, length);
    const auto result =
        slice == held->fail ? kStatusCryptoFailed : large::FrameSeal(key, nonces, plain, length, slot, capacity, tag, round, direction);
    held->After(slice);
    return result;
}
std::int32_t GatedFrameUnseal(const Key& key, const void* slot, std::size_t used, void* plain, std::size_t length,
    std::uint64_t tag, std::uint64_t round, Direction direction)
{
    auto* held = gate.load();
    if (!held) {
        return large::FrameUnseal(key, slot, used, plain, length, tag, round, direction);
    }
    const auto slice = held->Before(plain, length);
    const auto result = slice == held->fail ? kStatusCryptoFailed : large::FrameUnseal(key, slot, used, plain, length, tag, round, direction);
    held->After(slice);
    return result;
}
} // namespace secure_dma
int main(int argc, char** argv)
{
    assert(argc == 2);
    setenv("ASCEND_SECURE_DMA_LOG", "off", 1);
    setenv("ASCEND_SECURE_MEMCPY_KEY", "0000000000000000000000000000000000000000000000000000000000000000", 1);
    setenv("ASCEND_SECURE_MEMCPY_SYNC_MAX_BYTES", "256", 1);
    setenv("ASCEND_SECURE_MEMCPY_ASYNC_MAX_BYTES", "256", 1);
    if (std::string(argv[1]) == "config") {
        Settings();
    } else {
        ParallelH2D();
        ParallelD2H(false);
        ParallelD2H(true);
        ConfiguredWorkersAndDeviceSharing();
        CryptoFailureWaitsForOtherWorkers();
        CapturedParallelRounds();
    }
}
