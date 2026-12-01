#include "api.hpp"
#include "stream.hpp"
#include "memory/secure_dma/secure_dma_runtime.h"
#include "memory/secure_dma/secure_dma_small_graph_protocol.h"
#include "secure_dma/secure_dma_small_eager_device.h"
#include "memory/secure_dma/secure_dma_log.h"
#include "secure_dma/secure_dma_small_graph_device.h"
#include "secure_dma/secure_dma_large_device.h"
#include <chrono>
#include <thread>
#include <stdexcept>
namespace {
thread_local const secure_dma::Key* pairedDeviceKey = nullptr;
}
extern "C" bool SecureDmaResolveKey(std::uint8_t keyOut[32])
{
    if (pairedDeviceKey == nullptr || !pairedDeviceKey->valid) {
        return false;
    }
    std::copy(pairedDeviceKey->bytes, pairedDeviceKey->bytes + 32, keyOut);
    return true;
}
namespace {
template <class Check>
void Until(Check check)
{
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(4);
    while (!check()) {
        if (std::chrono::steady_clock::now() > deadline) {
            throw std::runtime_error("fake device timed out");
        }
        std::this_thread::yield();
    }
}
} // namespace
namespace cce {
namespace runtime {
// Simulate the external device boundary under the fake Driver mutex. All Host production
// code runs unchanged; real AICPU entry/protocol coverage lives in the sibling operator suite.
void Api::Execute(std::uint64_t anchor, secure_dma::OperatorKind kind)
{
    using namespace secure_dma;
    auto& driver = *device.Driver_();
    const auto magic = *reinterpret_cast<const std::uint32_t*>(anchor);
    std::lock_guard<std::mutex> lock(driver.mutex);
    executedProtocols.push_back(magic);
    pairedDeviceKey = &key;
    executedOperators.push_back(kind);
    switch (kind) {
        case OperatorKind::kSmallEager:
            (void)RunSmallEagerDeviceSide(anchor);
            break;
        case OperatorKind::kSmallGraph:
            (void)RunSmallGraphDeviceSide(anchor);
            break;
        case OperatorKind::kLarge:
            (void)RunLargeDeviceSide(anchor);
            break;
        default:
            throw std::runtime_error("unknown secure DMA operator kind");
    }
    pairedDeviceKey = nullptr;
}

} // namespace runtime
} // namespace cce
namespace secure_dma {
Dispatch::Dispatch(cce::runtime::Api& api) : api_(api) {}
Dispatch::~Dispatch()
{
    (void)kernels_;
    (void)binary_;
    (void)sideLoaded_;
    (void)operatorNames_;
}
std::int32_t Dispatch::Arm()
{
    armed_ = true;
    return kStatusOk;
}
std::int32_t Dispatch::SubmitOperator(cce::runtime::Stream* stream, std::uint64_t anchor, OperatorKind kind)
{
    if (stream == nullptr || anchor == 0U || static_cast<std::uint32_t>(kind) >= kOperatorCount) {
        return kStatusBadArgs;
    }
    if (api_.failOperator || api_.anchors.size() >= api_.failOperatorAfter) {
        return kStatusInternal;
    }
    api_.anchors.push_back(anchor);
    auto* api = &api_;
    stream->tasks.push_back([api, anchor, kind] { api->Execute(anchor, kind); });
    cce::runtime::Stream allocated(stream->Device_());
    allocated.id = api_.operatorTaskStream >= 0 ? api_.operatorTaskStream : stream->AllocTaskStreamId();
    struct Task {
        std::uint32_t id, taskSn;
    } task{++api_.nextTaskId, api_.nextTaskId + 100};
    return ObserveTaskSubmission("aicpu", &task, &allocated, [] { return kStatusOk; });
}
std::uint32_t HostCompletionBudgetMs() { return 200; }
} // namespace secure_dma

rtError_t cce::runtime::Api::MemWaitValue(
    const void* ptr, std::uint64_t value, std::uint32_t flag, cce::runtime::Stream* stream)
{
    if (beforeValueWait) {
        beforeValueWait();
    }
    if (failValueWait) {
        return RT_ERROR_INVALID_VALUE;
    }
    if (flag != 1U || value > 1U || (reinterpret_cast<uint64_t>(ptr) & 7U) != 0) {
        return RT_ERROR_INVALID_VALUE;
    }
    ++waitSubmissions;
    auto* driver = device.Driver_();
    stream->tasks.push_back([driver, ptr, value] {
        Until([&] {
            std::lock_guard<std::mutex> lock(driver->mutex);
            return *static_cast<const uint64_t*>(ptr) == value;
        });
    });
    cce::runtime::Stream allocated(stream->Device_());
    allocated.id = waitTaskStream >= 0 ? waitTaskStream : stream->AllocTaskStreamId();
    struct Task {
        std::uint32_t id, taskSn;
    } task{++nextTaskId, nextTaskId + 100};
    return secure_dma::ObserveTaskSubmission("value-wait", &task, &allocated, [] { return RT_ERROR_NONE; });
}
