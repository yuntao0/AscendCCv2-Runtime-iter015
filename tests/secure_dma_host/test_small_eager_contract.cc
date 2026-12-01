#include "api.hpp"
#include "device.hpp"
#include "stream.hpp"
#include "memory/secure_dma/secure_dma_engine.h"
#include "memory/secure_dma/secure_dma_completion.h"
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <thread>
#include <vector>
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
Key TestKey()
{
    Key k{};
    k.valid = 1;
    for (unsigned i = 0; i < 32; ++i)
        k.bytes[i] = i;
    return k;
}
template <class F>
bool Wait(F check)
{
    auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(100);
    while (!check()) {
        if (std::chrono::steady_clock::now() > end)
            return false;
        std::this_thread::yield();
    }
    return true;
}
void Wire()
{
    for (auto d : {Direction::kH2D, Direction::kD2H})
        for (auto len : {1U, 15U, 16U, 17U, 63U, 64U, 65U}) {
            Driver driver;
            Device device(driver, 0);
            Api api(device, TestKey());
            Stream stream(&device);
            auto engine = Engine::Create(api, device);
            std::vector<std::uint8_t> src(len, 0x29), dst(len, 0xc3);
            Check(engine && engine->CopyAsync(dst.data(), src.data(), len, d, &stream) == 0, "eager submission");
            Check(stream.Synchronize() == 0 && src == dst, "paired plaintext completion");
            Check(
                driver.wirePayloads.size() == 1 && driver.wirePayloads[0].size() == len + 40,
                "eager payload wire is L+40 without aligned frame");
            Check(driver.deviceAllocs == 1 && driver.hostAllocs == 1, "single Host and Device allocation");
            Check(api.waitSubmissions == 1 && api.anchors.size() == 1, "one ValueWait and one operator");
            unsigned init = 0, payload = 0, control = 0, complete = 0, other = 0;
            std::size_t payloadAt = 0, controlAt = 0;
            for (std::size_t i = 0; i < driver.transfers.size(); ++i) {
                auto& t = driver.transfers[i];
                switch (t.category) {
                    case Driver::TransferCategory::kInitialization:
                        ++init;
                        break;
                    case Driver::TransferCategory::kPayload:
                        ++payload;
                        payloadAt = i;
                        break;
                    case Driver::TransferCategory::kReady:
                        ++control;
                        controlAt = i;
                        Check(
                            t.bytes == 8 && t.word == (d == Direction::kH2D ? 1U : 0U),
                            "directional phase publish without extra result");
                        break;
                    case Driver::TransferCategory::kCompletion:
                        ++complete;
                        Check(t.bytes == 8, "packed result read");
                        break;
                    default:
                        ++other;
                        break;
                }
            }
            Check(
                init == 1 && payload == 1 && control == 1 && complete >= 1 && other == 0,
                "only init, CTR1, phase and packed completion Driver calls");
            Check(payloadAt < controlAt, "payload transfer precedes FULL upload or trailing EMPTY return");
            Check(driver.hostFrees == 1 && driver.deviceFrees == 1, "one-shot storage retired at Host completion");
            HostCompletion::ForgetStream(&stream);
        }
}
void D2HStart()
{
    Driver driver;
    Device device(driver, 0);
    Api api(device, TestKey());
    Stream stream(&device);
    auto engine = Engine::Create(api, device);
    std::uint8_t src[17] = {7}, dst[17]{};
    driver.holdWorkerCopies = true;
    Check(engine && engine->CopyAsync(dst, src, 17, Direction::kD2H, &stream) == 0, "D2H queues while worker paused");
    Check(Wait([&] { return driver.workerCopyWaiting.load(); }), "worker paused on first external Driver call");
    std::atomic<bool> produced{false};
    std::thread deviceRun([&] {
        stream.Run();
        produced = true;
    });
    bool beforeRelease = Wait([&] { return produced.load(); });
    Check(beforeRelease, "D2H Device production does not wait for first Host worker Driver call");
    Check(std::memcmp(dst, src, 17) != 0, "paused worker has not delivered Host plaintext");
    driver.holdWorkerCopies = false;
    deviceRun.join();
    Check(
        HostCompletion::WaitStream(&stream, 2000) == 0 && std::memcmp(dst, src, 17) == 0,
        "Host delivery completes after worker release");
}
} // namespace
int main(int argc, char** argv)
{
    setenv("ASCEND_SECURE_MEMCPY_KEY", "000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f", 1);
    if (argc > 1 && std::strcmp(argv[1], "d2h-start") == 0)
        D2HStart();
    else
        Wire();
    std::printf("eager contract: %d failures\n", failures);
    return failures ? 1 : 0;
}
