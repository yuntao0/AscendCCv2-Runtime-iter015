#pragma once
#include <cstdlib>
#include <cstdint>
#include <exception>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
using char_t = char;
using rtError_t = std::int32_t;
constexpr rtError_t RT_ERROR_NONE = 0;
constexpr rtError_t RT_ERROR_SECURE_MEMCPY_UNAVAILABLE = 4;
constexpr int RT_LOG_ERROR = 1;
template<class... Args> void ContextPolicyLog(int, const char*, Args...) {}
#define RT_LOG(level, ...) ContextPolicyLog(level, __VA_ARGS__)

namespace cce { namespace runtime { class Api; class Device; }}
namespace secure_dma {
enum class CreateMode { Success, ReturnNull, ThrowStandard, ThrowOther };
inline CreateMode& EngineMode() { static CreateMode value = CreateMode::Success; return value; }
inline unsigned& EngineCreateCalls() { static unsigned value = 0; return value; }
inline unsigned& EngineShutdownCalls() { static unsigned value = 0; return value; }
class Engine {
public:
    static std::shared_ptr<Engine> Create(cce::runtime::Api&, cce::runtime::Device&) {
        ++EngineCreateCalls();
        if (EngineMode() == CreateMode::ReturnNull) return nullptr;
        if (EngineMode() == CreateMode::ThrowStandard) throw std::runtime_error("creation failed");
        if (EngineMode() == CreateMode::ThrowOther) throw 17;
        return std::make_shared<Engine>();
    }
    void Shutdown() { ++EngineShutdownCalls(); }
};
}
namespace cce { namespace runtime {
class Api {};
class Device {};
class Runtime {
public:
    static Runtime* Instance() { static Runtime value; return &value; }
    Api* ApiImpl_() { return api; }
    Api* api = nullptr;
};
class Context {
public:
    explicit Context(Device* device) : device_(device) {}
    rtError_t AcquireSecureDmaEngine(std::shared_ptr<secure_dma::Engine>& engine);
    void ShutdownSecureDmaEngine();
    Device* device_;
    std::mutex secureDmaEngineMutex_;
    std::shared_ptr<secure_dma::Engine> secureDmaEngine_;
    bool secureDmaAttempted_ = false;
    rtError_t secureDmaArmingError_ = RT_ERROR_NONE;
};
}} // namespace cce::runtime
