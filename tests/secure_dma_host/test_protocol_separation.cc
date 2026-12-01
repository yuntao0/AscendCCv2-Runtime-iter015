#include "api.hpp"
#include "model/capture_model.hpp"
#include "memory/secure_dma/secure_dma_engine.h"
#include "memory/secure_dma/secure_dma_small_eager_protocol.h"
#include "memory/secure_dma/secure_dma_small_graph_protocol.h"
#include "memory/secure_dma/secure_dma_large_protocol.h"
#include <cstdio>
#include <type_traits>
using namespace secure_dma;
using namespace cce::runtime;
static_assert(!std::is_same<EagerSmallDescriptor, SmallGraphDescriptor>::value, "different eager/graph types");
static_assert(!std::is_same<SmallGraphDescriptor, LargeCopyDescriptor>::value, "different small/large types");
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
    setenv("ASCEND_SECURE_MEMCPY_ASYNC_MAX_BYTES", "64", 1);
    setenv("ASCEND_SECURE_DMA_LOG", "off", 1);
    for (bool graph : {false, true})
        for (auto length : {17U, 65U})
            for (auto direction : {Direction::kH2D, Direction::kD2H}) {
                Driver driver;
                Device device(driver, 0);
                Key key{};
                key.valid = 1;
                Api api(device, key);
                Stream stream(&device);
                CaptureModel model;
                auto engine = Engine::Create(api, device);
                std::vector<std::uint8_t> src(length, 0x39), dst(length, 0xce);
                auto result = graph ?
                                  engine->PrepareCaptured(dst.data(), src.data(), length, direction, &stream, &model) :
                                  engine->CopyAsync(dst.data(), src.data(), length, direction, &stream);
                Check(result == 0, "mode and size route submitted");
                const auto expected = length > 64 ? OperatorKind::kLarge :
                                                    (graph ? OperatorKind::kSmallGraph : OperatorKind::kSmallEager);
                for (auto anchor : api.anchors) {
                    std::uint32_t magic = 0;
                    std::memcpy(&magic, reinterpret_cast<void*>(anchor), 4);
                    Check(
                        magic == (length > 64 ? kLargeMagic : (graph ? kSmallGraphMagic : kSmallEagerMagic)),
                        "Host initializes the selected independent layout");
                }
                if (graph) {
                    Check(model.resources.size() == 1, "graph owns one resource");
                    Check(model.resources[0]->Activate(&stream), "graph activation");
                    stream.Replay();
                } else
                    stream.Run();
                Check(
                    HostCompletion::WaitStream(&stream, 2000) == 0 && src == dst,
                    "real selected reader delivers plaintext");
                Check(!api.executedOperators.empty(), "native Device operator executed");
                for (auto kind : api.executedOperators)
                    Check(
                        kind == expected,
                        "Device executes selected operator instead of inspecting descriptor to choose");
                HostCompletion::ForgetStream(&stream);
            }
    std::printf("Runtime three-path pairing: %d failures\n", failures);
    return failures ? 1 : 0;
}
