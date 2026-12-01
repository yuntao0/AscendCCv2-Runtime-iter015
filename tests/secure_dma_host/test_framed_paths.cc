#include "memory/secure_dma/secure_dma_small_graph_frame.h"
#include "memory/secure_dma/secure_dma_large_protocol.h"
#include "memory/secure_dma/secure_dma_small_eager_protocol.h"
#include "memory/secure_dma/secure_dma_engine.h"
#include "memory/secure_dma/secure_dma_completion.h"
#include "api.hpp"
#include "model/capture_model.hpp"
#include <algorithm>
#include <array>
#include <cassert>
#include <cstdlib>
#include <cstring>
#include <map>
#include <set>
#include <vector>
#include <sys/mman.h>
#include <unistd.h>

using namespace secure_dma;
using namespace secure_dma::small_graph;
using namespace cce::runtime;
namespace {
Key ValidKey()
{
    Key key{};
    key.valid = 1;
    return key;
}
class CounterNonce final : public NonceSource {
public:
    bool Next(uint8_t* out) override
    {
        std::fill(out, out + kNonceBytes, 0x37);
        out[kNonceBytes - 1] = ++next_;
        return true;
    }

private:
    uint8_t next_ = 0;
};
struct GuardedBytes {
    const size_t page = static_cast<size_t>(sysconf(_SC_PAGESIZE));
    uint8_t* mapping =
        static_cast<uint8_t*>(mmap(nullptr, page * 2, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0));
    explicit GuardedBytes(size_t bytes) : length(bytes)
    {
        assert(mapping != MAP_FAILED && length < page);
        std::memset(mapping, 0xAD, page);
        assert(mprotect(mapping + page, page, PROT_NONE) == 0);
    }
    ~GuardedBytes() { assert(munmap(mapping, page * 2) == 0); }
    uint8_t* Data() { return mapping + page - length; }
    size_t length;
};

// A rounded-up plaintext read/write, nonzero padding, accepted stale metadata or a loose wire
// length check fails these tests against the real frame helper and production CTR crypto.
void FrameBoundariesAndMalformedInput()
{
    const std::pair<uint64_t, uint64_t> sizes[] = {
        {0, 0},         {1, 128},       {63, 128}, {64, 128}, {65, 192}, {256, 320}, {268435392, 268435456},
        {268435393, 0}, {UINT64_MAX, 0}};
    for (const auto& size : sizes) {
        assert(FrameSize(size.first) == size.second);
    }
    const auto key = ValidKey();
    CounterNonce nonces;
    for (auto direction : {Direction::kH2D, Direction::kD2H}) {
        for (const size_t length : {1U, 63U, 64U, 65U}) {
            GuardedBytes plain(length), output(length);
            for (size_t i = 0; i < length; ++i) {
                plain.Data()[i] = uint8_t(i * 19U + 7U);
            }
            alignas(64) std::array<uint8_t, 256> frame;
            frame.fill(0xA5);
            const size_t used = length <= 64 ? 128 : 192;
            assert(FrameSeal(key, nonces, plain.Data(), length, frame.data(), used, 0x10203040, 7, direction) == 0);
            FramePrefix prefix{};
            SlotHeader slot{};
            std::memcpy(&prefix, frame.data(), 24);
            std::memcpy(&slot, frame.data() + 24, 40);
            assert(prefix.tag == 0x10203040 && prefix.round == 7 && prefix.magic == 0x46524d31U);
            assert(prefix.version == 1 && prefix.direction == uint8_t(direction) && prefix.reserved == 0);
            assert(slot.magic == 0x43545231U && slot.cipherLength == length);
            assert(std::all_of(frame.begin() + 64 + length, frame.begin() + used, [](uint8_t b) { return b == 0; }));
            assert(std::all_of(frame.begin() + used, frame.end(), [](uint8_t b) { return b == 0xA5; }));
            assert(FrameUnseal(key, frame.data(), used, output.Data(), length, 0x10203040, 7, direction) == 0);
            assert(std::equal(plain.Data(), plain.Data() + length, output.Data()) && output.Data()[-1] == 0xAD);

            // The prefix, CTR header and zero padding each have an independent refusal path.
            for (const size_t offset : {0U, 8U, 16U, 20U, 22U, 23U, 24U, 28U, 44U}) {
                frame[offset] ^= 1;
                std::fill(output.Data(), output.Data() + length, 0xCE);
                assert(FrameUnseal(key, frame.data(), used, output.Data(), length, 0x10203040, 7, direction) != 0);
                assert(std::all_of(output.Data(), output.Data() + length, [](uint8_t b) { return b == 0xCE; }));
                frame[offset] ^= 1;
            }
            if (64 + length < used) {
                frame[used - 1] = 1;
                assert(FrameUnseal(key, frame.data(), used, output.Data(), length, 0x10203040, 7, direction) != 0);
                frame[used - 1] = 0;
            }
            assert(FrameUnseal(key, frame.data(), used - 1, output.Data(), length, 0x10203040, 7, direction) != 0);
            assert(FrameUnseal(key, frame.data(), used + 64, output.Data(), length, 0x10203040, 7, direction) != 0);
            assert(FrameUnseal(key, frame.data() + 1, used, output.Data(), length, 0x10203040, 7, direction) != 0);
            assert(FrameUnseal(key, frame.data(), used, output.Data(), length, 0x10203040, 6, direction) != 0);
            assert(
                FrameSeal(key, nonces, plain.Data(), length, frame.data(), used + 64, 0x10203040, 7, direction) != 0);
            assert(FrameSeal(key, nonces, plain.Data(), length, frame.data() + 1, used, 0x10203040, 7, direction) != 0);
        }
    }
}

void PairedDeviceRefusalAndPackedErrors()
{
    Driver driver;
    Device device(driver, 0);
    Api api(device, ValidKey());
    alignas(64) std::array<uint8_t, 128> frame{};
    std::array<uint8_t, 17> plain{}, output{};
    plain.fill(0x31);
    output.fill(0xCE);
    SmallGraphDescriptor ctrl{};
    ctrl.magic = kSmallGraphMagic;
    ctrl.direction = uint32_t(Direction::kH2D);
    ctrl.deviceAddr = reinterpret_cast<uint64_t>(output.data());
    ctrl.deviceSlotAddr = reinterpret_cast<uint64_t>(frame.data());
    ctrl.totalLength = 17;
    ctrl.frameLength = 128;
    ctrl.tag = reinterpret_cast<uint64_t>(&ctrl);
    ctrl.round = 2;
    ctrl.state = kCopyReady;
    CounterNonce nonces;
    assert(
        FrameSeal(
            api.key, nonces, plain.data(), plain.size(), frame.data(), frame.size(), ctrl.tag, 1, Direction::kH2D) ==
        0);
    api.Execute(ctrl.tag, OperatorKind::kSmallGraph);
    assert(IsComplete(ctrl.state) && CompletionStatus(ctrl.state) == kStatusBadSlot);
    assert(ctrl.status == 0 && ctrl.round == 3 && output.front() == 0xCE && output.back() == 0xCE);

    ctrl.direction = uint32_t(Direction::kD2H);
    ctrl.round = 1;
    ctrl.state = kCopyReady;
    api.key.valid = 0;
    api.Execute(ctrl.tag, OperatorKind::kSmallGraph);
    assert(IsComplete(ctrl.state) && CompletionStatus(ctrl.state) == kStatusNoKey);
    assert(ctrl.status == 0 && ctrl.round == 2 && ctrl.nonce[11] == 1);
    api.key.valid = 1;
    ctrl.state = kCopyReady;
    api.Execute(ctrl.tag, OperatorKind::kSmallGraph);
    FramePrefix prefix{};
    SlotHeader slot{};
    std::memcpy(&prefix, frame.data(), 24);
    std::memcpy(&slot, frame.data() + 24, 40);
    assert(CompletionStatus(ctrl.state) == 0 && ctrl.round == 3 && prefix.round == 2);
    assert(slot.nonce[11] == 1 && ctrl.nonce[11] == 2);

    ctrl.round = UINT64_MAX;
    ctrl.state = kCopyReady;
    api.Execute(ctrl.tag, OperatorKind::kSmallGraph);
    assert(CompletionStatus(ctrl.state) == kStatusCryptoFailed && ctrl.round == UINT64_MAX && ctrl.nonce[11] == 2);
    ctrl.status = -7;
    ctrl.deviceAddr = 0;
    ctrl.deviceSlotAddr = 0;
    ctrl.state = kCopyReady;
    api.Execute(ctrl.tag, OperatorKind::kSmallGraph);
    assert(ctrl.state == UINT64_C(0xfffffff900000002) && CompletionStatus(ctrl.state) == -7);
    ctrl.magic = 0x53444631U;
    ctrl.state = UINT64_C(0xAABBCCDDEEFF0011);
    const SmallGraphDescriptor oldLayout = ctrl;
    api.Execute(ctrl.tag, OperatorKind::kSmallGraph);
    assert(std::memcmp(&ctrl, &oldLayout, sizeof(ctrl)) == 0);
}

void SmallD2HCanProduceBeforeHostDependency()
{
    Driver driver;
    Device device(driver, 0);
    Api api(device, ValidKey());
    auto engine = Engine::Create(api, device);
    assert(engine);
    Stream stream(&device);
    std::array<uint8_t, 17> input{}, output{};
    input.fill(0x37);
    output.fill(0xCE);
    auto predecessor = HostCompletion::Append(&stream);
    assert(engine->CopyAsync(output.data(), input.data(), input.size(), Direction::kD2H, &stream) == 0);
    stream.Run();
    assert(api.executedProtocols.size() == 1 && HostCompletion::QueryStream(&stream) == RT_ERROR_STREAM_NOT_COMPLETE);
    assert(std::all_of(output.begin(), output.end(), [](uint8_t b) { return b == 0xCE; }));
    predecessor->Finish(RT_ERROR_NONE);
    assert(HostCompletion::WaitStream(&stream, 2000) == 0 && input == output);
    HostCompletion::ForgetStream(&stream);
}

using Category = Driver::TransferCategory;
void TransportContract(Direction direction, size_t length, size_t maxFrame, size_t tailFrame, bool captured)
{
    Driver driver;
    Device device(driver, 0);
    Api api(device, ValidKey());
    auto engine = Engine::Create(api, device);
    assert(engine);
    Stream stream(&device);
    CaptureModel graph;
    std::vector<uint8_t> input(length), output(length + 2U, 0xCE);
    const size_t pieces = (length + 255U) / 256U;
    const bool large = length > 256;
    const bool eager = !captured && !large;
    const size_t capacity = large ? 320U : (eager ? length + 40U : maxFrame);
    const size_t expectedDevice = (large ? 2U : 1U) * capacity + pieces * 128U + 63U;
    const size_t expectedHost = (large ? 4U : 1U) * capacity + (eager ? 0U : 63U);
    if (captured) {
        assert(engine->PrepareCaptured(output.data() + 1, input.data(), length, direction, &stream, &graph) == 0);
    }
    std::set<std::array<uint8_t, 12>> nonces;
    size_t previousTransfers = 0, previousPayloads = 0;
    for (unsigned round = 1; round <= (captured ? 3U : 1U); ++round) {
        for (size_t i = 0; i < length; ++i) {
            input[i] = uint8_t(i * 131U + round * 17U);
        }
        std::fill(output.begin(), output.end(), 0xCE);
        if (captured) {
            assert(graph.resources.front()->Activate(&stream));
        } else {
            assert(engine->CopyAsync(output.data() + 1, input.data(), length, direction, &stream) == 0);
        }
        {
            std::lock_guard<std::mutex> lock(driver.mutex);
            assert(driver.deviceAllocs == 1 && driver.hostAllocs == 1);
            size_t deviceBytes = 0, hostBytes = 0;
            for (const auto& allocation : driver.allocations) {
                (allocation.second.host ? hostBytes : deviceBytes) += allocation.second.bytes;
            }
            assert(deviceBytes == expectedDevice && hostBytes == expectedHost);
            assert(api.anchors.size() == pieces);
        }
        if (captured) {
            stream.Replay();
        } else {
            stream.Run();
        }
        assert(HostCompletion::WaitStream(&stream, 2000) == 0);
        assert(output.front() == 0xCE && output.back() == 0xCE);
        assert(std::equal(input.begin(), input.end(), output.begin() + 1));
        std::lock_guard<std::mutex> lock(driver.mutex);
        std::map<Category, size_t> counts;
        size_t initialized = 0, complete = 0;
        for (size_t i = previousTransfers; i < driver.transfers.size(); ++i) {
            const auto& transfer = driver.transfers[i];
            ++counts[transfer.category];
            assert(transfer.category != Category::kOther && transfer.category != Category::kAbort);
            if (transfer.category == Category::kInitialization) {
                assert(transfer.bytes % 128U == 0 && transfer.bytes <= (eager ? 128U : capacity));
                initialized += transfer.bytes;
            } else if (transfer.category == Category::kPayload) {
                if (!eager) {
                    assert((transfer.bytes & 63U) == 0 && (transfer.src & 63U) == 0 && (transfer.dst & 63U) == 0);
                }
                assert(
                    transfer.kind ==
                    (direction == Direction::kH2D ? RT_MEMCPY_HOST_TO_DEVICE : RT_MEMCPY_DEVICE_TO_HOST));
            } else {
                assert(transfer.bytes == 8U);
                if (transfer.category == Category::kReady) {
                    assert(transfer.word == (eager && direction == Direction::kD2H ? 0U : 1U));
                } else if (
                    eager ? SmallPhase(transfer.word) == (direction == Direction::kH2D ? kSmallEmpty : kSmallFull) :
                            IsComplete(transfer.word)) {
                    assert((eager ? SmallStatus(transfer.word) : CompletionStatus(transfer.word)) == 0);
                    ++complete;
                }
            }
        }
        assert(counts[Category::kPayload] == pieces && counts[Category::kReady] == pieces);
        assert(counts[Category::kCompletion] >= pieces && complete >= pieces);
        assert(initialized == (round == 1 ? pieces * 128U : 0U));
        assert(
            counts[Category::kInitialization] ==
            (round == 1 ? (eager ? 1U : (pieces + capacity / 128U - 1U) / (capacity / 128U)) : 0U));
        assert(driver.wirePayloads.size() - previousPayloads == pieces);
        for (size_t piece = 0; piece < pieces; ++piece) {
            const auto& wire = driver.wirePayloads[previousPayloads + piece];
            const auto plainBytes = std::min<size_t>(256, length - piece * 256);
            FramePrefix prefix{};
            SlotHeader slot{};
            if (!eager) {
                std::memcpy(&prefix, wire.data(), 24);
            }
            std::memcpy(&slot, wire.data() + (eager ? 0U : 24U), 40);
            if (!eager) {
                assert(prefix.magic == 0x46524d31U && prefix.version == 1 && prefix.reserved == 0);
            }
            if (!eager) {
                assert(
                    prefix.tag == api.anchors[piece] && prefix.round == round &&
                    prefix.direction == uint8_t(direction));
            }
            assert(slot.magic == 0x43545231U && slot.cipherLength == plainBytes);
            assert(wire.size() == (eager ? length + 40U : (piece + 1 == pieces ? tailFrame : 320U)));
            if (!eager) {
                assert(std::all_of(wire.begin() + 64 + plainBytes, wire.end(), [](uint8_t b) { return b == 0; }));
            }
            std::array<uint8_t, 12> nonce{};
            std::copy(slot.nonce, slot.nonce + 12, nonce.begin());
            assert(nonces.insert(nonce).second);
            if (captured) {
                if (large) {
                    const auto* ctrl = reinterpret_cast<const LargeCopyDescriptor*>(api.anchors[piece]);
                    assert(ctrl->magic == kLargeMagic && ctrl->round == round + 1U && ctrl->status == 0);
                    assert(
                        secure_dma::large::IsComplete(ctrl->state) &&
                        secure_dma::large::CompletionStatus(ctrl->state) == 0);
                } else {
                    const auto* ctrl = reinterpret_cast<const SmallGraphDescriptor*>(api.anchors[piece]);
                    assert(ctrl->magic == kSmallGraphMagic && ctrl->round == round + 1U && ctrl->status == 0);
                    assert(IsComplete(ctrl->state) && CompletionStatus(ctrl->state) == 0);
                }
            }
        }
        previousTransfers = driver.transfers.size();
        previousPayloads = driver.wirePayloads.size();
    }
    stream.tasks.clear();
    HostCompletion::ForgetStream(&stream);
}
} // namespace
int main()
{
    setenv("ASCEND_SECURE_DMA_LOG", "off", 1);
    setenv("ASCEND_SECURE_MEMCPY_KEY", "0000000000000000000000000000000000000000000000000000000000000000", 1);
    setenv("ASCEND_SECURE_MEMCPY_ASYNC_MAX_BYTES", "256", 1);
    setenv("ASCEND_SECURE_MEMCPY_SYNC_MAX_BYTES", "256", 1);
    FrameBoundariesAndMalformedInput();
    PairedDeviceRefusalAndPackedErrors();
    SmallD2HCanProduceBeforeHostDependency();
    struct PacketCase {
        size_t plain, largestFrame, tailFrame;
    };
    const PacketCase packets[] = {{1, 128, 128},   {17, 128, 128},  {63, 128, 128},  {64, 128, 128},  {65, 192, 192},
                                  {191, 256, 256}, {192, 256, 256}, {193, 320, 320}, {255, 320, 320}, {256, 320, 320},
                                  {257, 320, 128}, {512, 320, 320}, {513, 320, 128}, {4383, 320, 128}};
    for (auto direction : {Direction::kH2D, Direction::kD2H}) {
        for (bool captured : {false, true}) {
            for (const auto& packet : packets) {
                TransportContract(direction, packet.plain, packet.largestFrame, packet.tailFrame, captured);
            }
        }
    }
}
