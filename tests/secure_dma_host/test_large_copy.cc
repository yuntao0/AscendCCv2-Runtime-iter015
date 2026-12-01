#include "memory/secure_dma/secure_dma_large_copy.h"
#include "memory/secure_dma/secure_dma_completion.h"
#include "memory/secure_dma/secure_dma_large_protocol.h"
#include "api.hpp"
#include "stream.hpp"
#include <algorithm>
#include <array>
#include <atomic>
#include <cassert>
#include <chrono>
#include <cstdlib>
#include <set>
#include <thread>
#include <vector>
#include <sys/mman.h>
#include <unistd.h>
using namespace secure_dma;
using namespace secure_dma::large;
using namespace cce::runtime;
namespace {
template<class Check> void Until(Check check) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (!check()) { assert(std::chrono::steady_clock::now() < deadline); std::this_thread::yield(); }
}
struct Fixture {
    Driver driver;
    Device device{driver, 0};
    Key key{};
    Api api;
    Dispatch dispatch;
    ProgressExecutor executor;
    ProgressExecutor transportExecutor;
    LargeCopyQueue queue;
    Fixture() : api(device, ValidKey()), dispatch(api), queue(&driver, 0, key, dispatch, executor, transportExecutor, 2) {
        assert(executor.Start(2));
        assert(transportExecutor.Start(1));
    }
    Key ValidKey() { key.valid = 1; return key; }
    ~Fixture() { queue.Shutdown(); executor.Shutdown(); transportExecutor.Shutdown(); }
    rtError_t Copy(Stream& stream, std::vector<uint8_t>& out, const std::vector<uint8_t>& in,
                   Direction direction, uint64_t slice = 256) {
        return queue.Copy({direction, reinterpret_cast<uint64_t>(in.data()),
            reinterpret_cast<uint64_t>(out.data()), in.size()}, &stream, slice, CopyLogContext{});
    }
};
void Pattern(std::vector<uint8_t>& data) {
    for (size_t i = 0; i < data.size(); ++i) { data[i] = static_cast<uint8_t>(i * 131U + (i >> 8U)); }
}

// Wrong slice offsets, a third payload allocation, premature slot reuse, lost tail or nonce reuse
// all fail the real Runtime -> real AICPU crypto -> final plaintext comparison below.
std::pair<uint64_t, uint64_t> Correctness(Direction direction, size_t bytes) {
    Fixture f; Stream stream(&f.device);
    std::vector<uint8_t> input(bytes), output(bytes, 0xCE); Pattern(input);
    assert(f.Copy(stream, output, input, direction) == RT_ERROR_NONE);
    const size_t pieces = (bytes + 255U) / 256U;
    assert(f.api.anchors.size() == pieces && stream.tasks.size() == pieces * 2U);
    std::set<uint64_t> slots;
    std::set<std::array<uint8_t, kNonceBytes>> nonces;
    uint64_t payloadBytes = 0, hostBytes = 0;
    {
        std::lock_guard<std::mutex> lock(f.driver.mutex);
        for (size_t i = 0; i < pieces; ++i) {
            const auto* ctrl = reinterpret_cast<const LargeCopyDescriptor*>(f.api.anchors[i]);
            assert(ctrl->magic == kLargeMagic && ctrl->totalLength == std::min<size_t>(256, bytes - i * 256));
            const auto* devicePlain = direction == Direction::kH2D ? output.data() : input.data();
            assert(ctrl->deviceAddr == reinterpret_cast<uint64_t>(devicePlain) + i * 256);
            assert(ctrl->tag == f.api.anchors[i] && ctrl->round == 1);
            assert((ctrl->deviceSlotAddr & 63U) == 0 && ctrl->frameLength == (i + 1 == pieces ? 128U : 320U));
            slots.insert(ctrl->deviceSlotAddr);
            if (i >= 2) {
                assert(ctrl->deviceSlotAddr == reinterpret_cast<const LargeCopyDescriptor*>(f.api.anchors[i-2])->deviceSlotAddr);
            }
        }
        assert(slots.size() == 2);
        for (const auto& allocation : f.driver.allocations) {
            if (allocation.second.host) { hostBytes += allocation.second.bytes; }
            if (!allocation.second.host) { payloadBytes += allocation.second.bytes; }
        }
        assert(f.driver.deviceAllocs == 1 && f.driver.hostAllocs == 1);
    }
    assert(payloadBytes == 2U * 320U + pieces * 128U + 63U && hostBytes == 4U * 320U + 63U);
    payloadBytes -= pieces * 128U + 63U; // Fixed two-frame storage is independent of descriptor count.
    // Observe only before the operator runs. The final device state permits immediate owner release.
    for (size_t i = 0; i < pieces; ++i) {
        auto native = stream.tasks[i * 2 + 1]; const auto address = f.api.anchors[i];
        stream.tasks[i * 2 + 1] = [&, native, address] {
            {
                std::lock_guard<std::mutex> lock(f.driver.mutex);
                const auto* ctrl = reinterpret_cast<const LargeCopyDescriptor*>(address);
                std::array<uint8_t, kNonceBytes> nonce{};
                const auto* frameNonce = reinterpret_cast<const SlotHeader*>(ctrl->deviceSlotAddr + 24U)->nonce;
                const auto* usedNonce = ctrl->direction == static_cast<uint32_t>(Direction::kH2D) ? frameNonce : ctrl->nonce;
                std::copy(usedNonce, usedNonce + kNonceBytes, nonce.begin());
                assert(nonces.insert(nonce).second);
            }
            native();
        };
    }
    stream.Run();
    assert(HostCompletion::WaitStream(&stream, 2000) == RT_ERROR_NONE);
    assert(input == output && f.api.executedProtocols.size() == pieces);
    {
        std::lock_guard<std::mutex> lock(f.driver.mutex);
        assert(f.driver.allocations.empty());
        assert(f.driver.hostAllocs == f.driver.hostFrees && f.driver.deviceAllocs == f.driver.deviceFrees);
    }
    HostCompletion::ForgetStream(&stream);
    return {payloadBytes, hostBytes};
}
void HealthyPendingDependency() {
    // A healthy predecessor can take longer than the follower's stall budget. Waiting for its
    // Host frontier is not a stall in the follower, in either direct or event-linked ordering.
    for (const bool viaEvent : {false, true}) {
        Fixture f; Stream source(&f.device), destination(&f.device); int event;
        Stream& follower = viaEvent ? destination : source;
        std::vector<uint8_t> input(7 * 256 + 17), middle(input.size(), 0xCE), output(input.size(), 0xAB);
        Pattern(input);
        assert(f.Copy(source, middle, input, Direction::kD2H) == RT_ERROR_NONE);
        for (size_t i = 1; i < source.tasks.size(); i += 2) {
            auto native = source.tasks[i];
            source.tasks[i] = [native] { std::this_thread::sleep_for(std::chrono::milliseconds(60)); native(); };
        }
        if (viaEvent) {
            assert(HostCompletion::Record(&event, &source) == RT_ERROR_NONE);
            assert(HostCompletion::Depend(&follower, &event) == RT_ERROR_NONE);
        }
        assert(f.Copy(follower, output, middle, Direction::kH2D) == RT_ERROR_NONE);
        if (viaEvent) {
            std::thread device([&] { source.Run(); }); follower.Run(); device.join();
        } else { source.Run(); }
        assert(HostCompletion::WaitStream(&follower, 2000) == RT_ERROR_NONE);
        assert(output == input && middle == input);
        HostCompletion::ForgetStream(&source); HostCompletion::ForgetStream(&destination);
        if (viaEvent) { HostCompletion::ForgetEvent(&event); }
    }
}
void HealthyLongRequest() {
    Fixture f; Stream stream(&f.device);
    std::vector<uint8_t> input(5 * 256 + 17), output(input.size(), 0xCE); Pattern(input);
    assert(f.Copy(stream, output, input, Direction::kH2D) == RT_ERROR_NONE);
    for (size_t i = 1; i < stream.tasks.size(); i += 2) {
        auto native = stream.tasks[i];
        stream.tasks[i] = [native] { std::this_thread::sleep_for(std::chrono::milliseconds(60)); native(); };
    }
    stream.Run();
    assert(HostCompletion::WaitStream(&stream, 2000) == RT_ERROR_NONE && input == output);
    assert(f.driver.allocations.empty()); HostCompletion::ForgetStream(&stream);
}
void BoundedSubmission() {
    // Task allocation can block once the native queue is full. Progress must already be running
    // while Copy is submitting, or the first READY wait prevents all later submissions forever.
    for (auto direction : {Direction::kH2D, Direction::kD2H}) {
        Fixture f; Stream stream(&f.device);
        std::vector<uint8_t> input(9 * 256 + 17), output(input.size(), 0xCE); Pattern(input);
        unsigned drains = 0;
        f.api.beforeValueWait = [&] {
            if (f.api.waitSubmissions != 0 && f.api.waitSubmissions % 2 == 0) {
                stream.Run(); ++drains;
                // Retirement of the prefix must not release the request during a native submission.
                std::lock_guard<std::mutex> lock(f.driver.mutex);
                assert(f.driver.deviceFrees == 0 && f.driver.hostFrees == 0);
            }
        };
        assert(f.Copy(stream, output, input, direction) == RT_ERROR_NONE);
        assert(drains == 4); stream.Run();
        assert(HostCompletion::WaitStream(&stream, 2000) == RT_ERROR_NONE && output == input);
        assert(f.driver.allocations.empty()); HostCompletion::ForgetStream(&stream);
    }
}
void ConcurrentLargeAdmission() {
    Fixture f; Stream stream(&f.device);
    std::vector<uint8_t> a(9 * 256 + 17, 0x41), b(a.size(), 0x42), outA(a.size()), outB(a.size());
    std::atomic<unsigned> entering{0}; std::atomic<bool> firstPaused{false}, releaseFirst{false}, secondStarted{false};
    f.api.beforeValueWait = [&] {
        if (entering.fetch_add(1) == 0) {
            firstPaused.store(true); Until([&] { return releaseFirst.load(); });
        }
    };
    rtError_t resultA = RT_ERROR_NONE, resultB = RT_ERROR_NONE;
    std::thread first([&] { resultA = f.Copy(stream, outA, a, Direction::kH2D); });
    Until([&] { return firstPaused.load(); });
    std::thread second([&] { secondStarted.store(true); resultB = f.Copy(stream, outB, b, Direction::kH2D); });
    Until([&] { return secondStarted.load(); });
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
    releaseFirst.store(true); first.join(); second.join();
    assert(resultA == RT_ERROR_NONE && resultB == RT_ERROR_NONE);
    stream.Run();
    assert(HostCompletion::WaitStream(&stream, 2000) == RT_ERROR_NONE && outA == a && outB == b);
    HostCompletion::ForgetStream(&stream);
}
void AdmissionFailureAndCancel() {
    // The first device operator fails while the third native submission is draining a full queue.
    // Workers must publish abort before admission returns, with all Device storage still retained.
    for (auto direction : {Direction::kH2D, Direction::kD2H}) {
        Fixture f; Stream stream(&f.device);
        std::vector<uint8_t> input(9 * 256 + 17, 0x41), output(input.size(), 0xCE);
        f.api.beforeValueWait = [&] {
            if (f.api.waitSubmissions == 2) {
                f.api.key.valid = 0; stream.Run();
                const auto pending = f.api.anchors.front() + 2 * sizeof(LargeCopyDescriptor);
                Until([&] {
                    std::lock_guard<std::mutex> lock(f.driver.mutex);
                    return reinterpret_cast<const LargeCopyDescriptor*>(pending)->status != kStatusOk;
                });
                std::lock_guard<std::mutex> lock(f.driver.mutex);
                assert(f.driver.hostFrees == 0 && f.driver.deviceFrees == 0);
            }
        };
        assert(f.Copy(stream, output, input, direction) == RT_ERROR_SECURE_MEMCPY_UNAVAILABLE);
        stream.Run();
        assert(HostCompletion::WaitStream(&stream, 2000) == RT_ERROR_SECURE_MEMCPY_UNAVAILABLE);
        assert(f.driver.hostAllocs == f.driver.hostFrees && f.driver.deviceFrees == 0);
        assert(std::all_of(output.begin(), output.end(), [](uint8_t b) { return b == 0xCE; }));
        HostCompletion::ForgetStream(&stream);
    }
    // Shutdown reaches a request inside native admission; it must not be excluded by the queue
    // mutex. Its status-only abort breaks the blocked prefix wait before it joins the submitter.
    Fixture f; Stream stream(&f.device);
    auto dependency = HostCompletion::Append(&stream);
    std::vector<uint8_t> input(9 * 256 + 17, 0x42), output(input.size(), 0xCE);
    std::atomic<bool> admission{false}; std::atomic<rtError_t> result{RT_ERROR_NONE};
    f.api.beforeValueWait = [&] {
        if (f.api.waitSubmissions == 2) { admission.store(true); stream.Run(); }
    };
    std::thread submit([&] { result.store(f.Copy(stream, output, input, Direction::kH2D)); });
    Until([&] { return admission.load(); });
    f.queue.Shutdown(); submit.join();
    assert(result.load() == RT_ERROR_SECURE_MEMCPY_UNAVAILABLE);
    stream.Run(); dependency->Finish(RT_ERROR_NONE);
    assert(HostCompletion::WaitStream(&stream, 2000) == RT_ERROR_SECURE_MEMCPY_UNAVAILABLE);
    assert(f.driver.hostAllocs == f.driver.hostFrees && f.driver.deviceFrees == 0);
    assert(std::all_of(output.begin(), output.end(), [](uint8_t b) { return b == 0xCE; }));
    HostCompletion::ForgetStream(&stream);
}
void StalledRequest() {
    Fixture f; Stream stream(&f.device); auto prefix = HostCompletion::Append(&stream);
    std::vector<uint8_t> input(785, 0x42), output(input.size(), 0xCE);
    assert(f.Copy(stream, output, input, Direction::kH2D) == RT_ERROR_NONE);
    auto ticket = HostCompletion::Snapshot(&stream);
    std::this_thread::sleep_for(std::chrono::milliseconds(240));
    assert(ticket->result.load() == RT_ERROR_STREAM_NOT_COMPLETE);
    prefix->Finish(RT_ERROR_NONE); // The request now receives its full independent stall budget.
    Until([&] { return ticket->result.load() != RT_ERROR_STREAM_NOT_COMPLETE; });
    assert(ticket->result.load() == RT_ERROR_SECURE_MEMCPY_UNAVAILABLE);
    stream.Run();
    assert(HostCompletion::WaitStream(&stream, 2000) == RT_ERROR_SECURE_MEMCPY_UNAVAILABLE);
    assert(f.driver.hostAllocs == f.driver.hostFrees && f.driver.deviceFrees == 0);
    HostCompletion::ForgetStream(&stream);
}
void DependencyFailure() {
    for (auto direction : {Direction::kH2D, Direction::kD2H}) {
        Fixture f; Stream stream(&f.device); auto prefix = HostCompletion::Append(&stream);
        std::vector<uint8_t> input(785, 0x42), output(input.size(), 0xCE);
        assert(f.Copy(stream, output, input, direction) == RT_ERROR_NONE);
        auto ticket = HostCompletion::Snapshot(&stream);
        prefix->Finish(RT_ERROR_SECURE_MEMCPY_UNAVAILABLE);
        Until([&] { return ticket->result.load() != RT_ERROR_STREAM_NOT_COMPLETE; });
        assert(ticket->result.load() == RT_ERROR_SECURE_MEMCPY_UNAVAILABLE);
        stream.Run();
        assert(std::all_of(output.begin(), output.end(), [](uint8_t b) { return b == 0xCE; }));
        assert(f.driver.hostAllocs == f.driver.hostFrees && f.driver.deviceFrees == 0);
        HostCompletion::ForgetStream(&stream);
    }
}
void Dependencies() {
    for (auto direction : {Direction::kH2D, Direction::kD2H}) {
        Fixture f; Stream stream(&f.device); int event;
        auto prefix = HostCompletion::Append(&stream);
        std::vector<uint8_t> input(3 * 256 + 17), output(input.size(), 0xCE); Pattern(input);
        assert(f.Copy(stream, output, input, direction) == RT_ERROR_NONE);
        assert(HostCompletion::Record(&event, &stream) == RT_ERROR_NONE);
        if (direction == Direction::kD2H) {
            // Four private Host buffers let all device slices retire while Host delivery is gated.
            stream.Run();
            assert(f.api.executedProtocols.size() == 4);
        } else {
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
            std::lock_guard<std::mutex> lock(f.driver.mutex);
            for (auto address : f.api.anchors) {
                assert(reinterpret_cast<const LargeCopyDescriptor*>(address)->state == kCopyBlocked);
            }
        }
        assert(std::all_of(output.begin(), output.end(), [](uint8_t b) { return b == 0xCE; }));
        assert(HostCompletion::QueryStream(&stream) == RT_ERROR_STREAM_NOT_COMPLETE);
        assert(HostCompletion::QueryEvent(&event) == RT_ERROR_EVENT_NOT_COMPLETE);
        prefix->Finish(RT_ERROR_NONE);
        if (direction == Direction::kH2D) { stream.Run(); }
        assert(HostCompletion::WaitEvent(&event, 2000) == RT_ERROR_NONE && input == output);
        HostCompletion::ForgetEvent(&event); HostCompletion::ForgetStream(&stream);
    }
    // A downstream H2D observes the entire D2H plaintext through an event dependency.
    Fixture f; Stream source(&f.device), downstream(&f.device); int event;
    std::vector<uint8_t> input(4 * 256 + 17), middle(input.size(), 0), output(input.size(), 0); Pattern(input);
    auto prefix = HostCompletion::Append(&source);
    assert(f.Copy(source, middle, input, Direction::kD2H) == RT_ERROR_NONE);
    assert(HostCompletion::Record(&event, &source) == RT_ERROR_NONE);
    assert(HostCompletion::Depend(&downstream, &event) == RT_ERROR_NONE);
    assert(f.Copy(downstream, output, middle, Direction::kH2D) == RT_ERROR_NONE);
    prefix->Finish(RT_ERROR_NONE);
    std::thread device([&] { source.Run(); }); downstream.Run(); device.join();
    assert(HostCompletion::WaitStream(&downstream, 2000) == RT_ERROR_NONE && output == input);
    HostCompletion::ForgetEvent(&event); HostCompletion::ForgetStream(&source); HostCompletion::ForgetStream(&downstream);
}
void InvalidAndFailure() {
    Fixture f; Stream stream(&f.device); std::vector<uint8_t> in(785), out(in.size());
    const TransferPlan valid{Direction::kH2D, reinterpret_cast<uint64_t>(in.data()),
        reinterpret_cast<uint64_t>(out.data()), in.size()};
    for (const uint64_t slice : {uint64_t(0), uint64_t(785), kSyncCopySliceBytes + 1}) {
        assert(f.queue.Copy(valid, &stream, slice, CopyLogContext{}) == RT_ERROR_INVALID_VALUE);
    }
    auto bad = valid; bad.srcAddr = UINTPTR_MAX;
    assert(f.queue.Copy(bad, &stream, 256, CopyLogContext{}) == RT_ERROR_INVALID_VALUE);
    bad = valid; bad.direction = static_cast<Direction>(2);
    assert(f.queue.Copy(bad, &stream, 256, CopyLogContext{}) == RT_ERROR_INVALID_VALUE);
    assert(HostCompletion::MarkHostProducer(&stream) == RT_ERROR_NONE);
    assert(f.queue.Copy(valid, &stream, 256, CopyLogContext{}) == RT_ERROR_SECURE_MEMCPY_UNAVAILABLE);
    assert(f.driver.deviceAllocs == 0 && f.driver.hostAllocs == 0 && stream.tasks.empty());
    HostCompletion::ForgetStream(&stream);
    for (unsigned failure = 0; failure < 4; ++failure) {
        Fixture failed; Stream target(&failed.device);
        failed.driver.failDevice = failure == 0; failed.driver.failHost = failure == 1;
        failed.api.failValueWait = failure == 2; failed.api.failOperator = failure == 3;
        assert(failed.Copy(target, out, in, Direction::kH2D) != RT_ERROR_NONE);
        failed.queue.Shutdown();
        target.Run(); // An accepted value-wait without an operator must have been unblocked.
        assert(failed.driver.hostAllocs == failed.driver.hostFrees);
        if (failure < 2) { assert(failed.driver.allocations.empty()); }
        else { assert(!failed.driver.allocations.empty()); }
        HostCompletion::ForgetStream(&target);
    }
    // Transport admission can fail after several crypto jobs were accepted. Those jobs must
    // retire without touching Host memory, native submission or a plaintext fallback.
    for (bool rejectTransport : {false, true}) {
        Fixture stopped; Stream target(&stopped.device);
        if (rejectTransport) { stopped.transportExecutor.Shutdown(); }
        else { stopped.executor.Shutdown(); }
        std::fill(out.begin(), out.end(), 0xD1);
        assert(stopped.Copy(target, out, in, Direction::kH2D) == RT_ERROR_SECURE_MEMCPY_UNAVAILABLE);
        assert(HostCompletion::WaitStream(&target, 2000) == RT_ERROR_SECURE_MEMCPY_UNAVAILABLE);
        assert(stopped.api.anchors.empty() && target.tasks.empty());
        assert(stopped.driver.allocations.empty());
        assert(std::all_of(out.begin(), out.end(), [](uint8_t b) { return b == 0xD1; }));
        HostCompletion::ForgetStream(&target);
    }
    // The third operator fails after two complete wait/operator pairs. All three accepted waits
    // must drain through the unchanged AICPU status-abort entry without touching payload buffers.
    for (auto direction : {Direction::kH2D, Direction::kD2H}) {
        Fixture partial; Stream target(&partial.device); std::fill(out.begin(), out.end(), 0xD1);
        partial.api.failOperatorAfter = 2;
        assert(partial.Copy(target, out, in, direction) == RT_ERROR_SECURE_MEMCPY_UNAVAILABLE);
        assert(partial.api.anchors.size() == 2 && partial.api.waitSubmissions == 3);
        target.Run();
        assert(partial.api.executedProtocols.size() == 2);
        assert(std::all_of(out.begin(), out.end(), [](uint8_t b) { return b == 0xD1; }));
        assert(partial.driver.hostAllocs == partial.driver.hostFrees && partial.driver.deviceFrees == 0);
        HostCompletion::ForgetStream(&target);
    }
    // Failure of the synchronous ciphertext transport reaches Host completion and is quarantined.
    {
        Fixture failed; Stream target(&failed.device); auto prefix = HostCompletion::Append(&target);
        assert(failed.Copy(target, out, in, Direction::kH2D) == RT_ERROR_NONE);
        failed.driver.failCopies = true; prefix->Finish(RT_ERROR_NONE);
        assert(HostCompletion::WaitStream(&target, 2000) == RT_ERROR_SECURE_MEMCPY_UNAVAILABLE);
        assert(failed.driver.hostAllocs == failed.driver.hostFrees && failed.driver.deviceFrees == 0);
        // A persistently failing driver cannot publish abort; native waits need device reset.
        HostCompletion::ForgetStream(&target);
    }
    for (auto direction : {Direction::kH2D, Direction::kD2H}) {
        Fixture failed; Stream target(&failed.device); std::fill(out.begin(), out.end(), 0xC7);
        failed.api.key.valid = 0;
        assert(failed.Copy(target, out, in, direction) == RT_ERROR_NONE);
        target.Run();
        assert(HostCompletion::WaitStream(&target, 2000) == RT_ERROR_SECURE_MEMCPY_UNAVAILABLE);
        assert(std::all_of(out.begin(), out.end(), [](uint8_t b) { return b == 0xC7; }));
        assert(failed.driver.hostAllocs == failed.driver.hostFrees);
        HostCompletion::ForgetStream(&target);
    }
}
void Cancellation() {
    // A native transport step may be running outside the state lock. Cancel must wait for it.
    Fixture f; Stream stream(&f.device);
    std::vector<uint8_t> input(785, 0x42), output(input.size(), 0xCE);
    f.driver.holdCipherReads = true;
    assert(f.Copy(stream, output, input, Direction::kD2H) == RT_ERROR_NONE);
    auto completion = HostCompletion::Snapshot(&stream);
    std::thread device([&] { stream.Run(); });
    Until([&] { return f.driver.cipherReadWaiting.load(); });
    std::atomic<bool> cancelling{false}, returned{false};
    std::thread cancel([&] { cancelling.store(true); HostCompletion::ForgetStream(&stream); returned.store(true); });
    Until([&] { return cancelling.load(); });
    std::this_thread::sleep_for(std::chrono::milliseconds(2)); assert(!returned.load());
    f.driver.holdCipherReads = false;
    cancel.join(); device.join();
    assert(completion->Query() == RT_ERROR_SECURE_MEMCPY_UNAVAILABLE);
    assert(std::all_of(output.begin(), output.end(), [](uint8_t b) { return b == 0xCE; }));
    assert(f.driver.hostAllocs == f.driver.hostFrees && !f.driver.allocations.empty());

    // A Stream can disappear after cancellation. Protect its Host business buffer before native
    // queued operators run: status-only abort must skip all plaintext reads/writes.
    for (auto direction : {Direction::kH2D, Direction::kD2H}) {
        Fixture stopped; Stream target(&stopped.device);
        const auto page = static_cast<size_t>(sysconf(_SC_PAGESIZE));
        void* host = mmap(nullptr, page, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
        assert(host != MAP_FAILED);
        std::vector<uint8_t> deviceBytes(page, 0x4A);
        auto prefix = HostCompletion::Append(&target);
        const uint64_t hostAddr = reinterpret_cast<uint64_t>(host), devAddr = reinterpret_cast<uint64_t>(deviceBytes.data());
        const TransferPlan plan{direction, direction == Direction::kH2D ? hostAddr : devAddr,
            direction == Direction::kH2D ? devAddr : hostAddr, page};
        assert(stopped.queue.Copy(plan, &target, 256, CopyLogContext{}) == RT_ERROR_NONE);
        stopped.queue.Shutdown();
        assert(mprotect(host, page, PROT_NONE) == 0);
        target.Run();
        assert(stopped.driver.hostAllocs == stopped.driver.hostFrees);
        prefix->Finish(RT_ERROR_NONE); HostCompletion::ForgetStream(&target);
        assert(munmap(host, page) == 0);
    }
}
}
int main() {
    setenv("ASCEND_SECURE_DMA_LOG", "off", 1);
    HealthyPendingDependency(); ConcurrentLargeAdmission(); HealthyLongRequest(); BoundedSubmission(); AdmissionFailureAndCancel(); StalledRequest(); DependencyFailure();
    for (auto direction : {Direction::kH2D, Direction::kD2H}) {
        const auto shortRequest = Correctness(direction, 3 * 256 + 17);
        const auto longRequest = Correctness(direction, 17 * 256 + 31);
        assert(shortRequest == longRequest); // Payload + Host staging bound is independent of total bytes.
    }
    Dependencies(); InvalidAndFailure(); Cancellation();
}
