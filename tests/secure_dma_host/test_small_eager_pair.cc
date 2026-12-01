#include "api.hpp"
#include "stream.hpp"
#include "memory/secure_dma/secure_dma_engine.h"
#include "memory/secure_dma/secure_dma_small_eager_protocol.h"
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <sys/mman.h>
#include <unistd.h>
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
Key KeyValue()
{
    Key key{};
    key.valid = 1;
    return key;
}
void ErrorWords()
{
    for (auto direction : {Direction::kH2D, Direction::kD2H})
        for (auto status : {-7, 23, static_cast<int>(kStatusNoKey)}) {
            Driver driver;
            Device device(driver, 0);
            Api api(device, KeyValue());
            Stream stream(&device);
            auto engine = Engine::Create(api, device);
            unsigned char src[17] = {5}, dst[17];
            std::memset(dst, 0xce, sizeof(dst));
            if (status == kStatusNoKey)
                api.key.valid = 0;
            else
                api.beforeValueWait = [&] {
                    std::lock_guard<std::mutex> lock(driver.mutex);
                    auto* c = reinterpret_cast<EagerSmallDescriptor*>(*driver.descriptors.begin());
                    c->abortStatus = status;
                };
            Check(
                engine && engine->CopyAsync(dst, src, sizeof(src), direction, &stream) == 0,
                "error fixture submits real eager path");
            Check(
                stream.Synchronize() == RT_ERROR_SECURE_MEMCPY_UNAVAILABLE,
                "positive and negative Device result finish Host ticket with error");
            Check(
                std::all_of(dst, dst + 17, [](auto b) { return b == 0xce; }),
                "Device failure never delivers Host/business plaintext");
            Check(driver.hostFrees == 1 && driver.deviceFrees == 1, "proven terminal failure retires private buffers");
            HostCompletion::ForgetStream(&stream);
        }
}
void AllocationFailure()
{
    for (bool host : {false, true}) {
        Driver driver;
        Device device(driver, 0);
        Api api(device, KeyValue());
        Stream stream(&device);
        auto engine = Engine::Create(api, device);
        driver.failHost = host;
        driver.failDevice = !host;
        unsigned char src[17]{}, dst[17]{};
        Check(
            engine && engine->CopyAsync(dst, src, 17, Direction::kH2D, &stream) == RT_ERROR_MEMORY_ALLOCATION,
            "allocation failure is returned without fallback");
        Check(api.waitSubmissions == 0 && api.anchors.empty(), "allocation failure submits no native work");
        Check(driver.allocations.empty(), "partial allocation is cleaned before submission");
        HostCompletion::ForgetStream(&stream);
    }
}
void PartialSubmission()
{
    const auto page = static_cast<std::size_t>(sysconf(_SC_PAGESIZE));
    for (auto d : {Direction::kH2D, Direction::kD2H}) {
        Driver driver;
        Device device(driver, 0);
        Api api(device, KeyValue());
        Stream stream(&device);
        auto engine = Engine::Create(api, device);
        auto* business =
            static_cast<unsigned char*>(mmap(nullptr, page * 2, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0));
        if (business == MAP_FAILED)
            std::abort();
        api.failOperator = true;
        Check(
            engine &&
                engine->CopyAsync(business + page, business, 17, d, &stream) == RT_ERROR_SECURE_MEMCPY_UNAVAILABLE,
            "partly accepted submission returns failure");
        Check(api.waitSubmissions == 1 && api.anchors.empty(), "failed operator does not retry another entry");
        Check(
            mprotect(business, page * 2, PROT_NONE) == 0, "caller may revoke business pages after cancellation fence");
        stream.Run();
        Check(
            driver.hostFrees == 1 && driver.deviceFrees == 0, "unproven Device target quarantined; Host work retired");
        HostCompletion::ForgetStream(&stream);
        munmap(business, page * 2);
    }
}
} // namespace
int main()
{
    setenv("ASCEND_SECURE_MEMCPY_KEY", "0000000000000000000000000000000000000000000000000000000000000000", 1);
    setenv("ASCEND_SECURE_DMA_LOG", "off", 1);
    ErrorWords();
    AllocationFailure();
    PartialSubmission();
    std::printf("eager paired failure contracts: %d failures\n", failures);
    return failures ? 1 : 0;
}
