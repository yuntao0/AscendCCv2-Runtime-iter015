// The generated include contains the unchanged production policy and Context acquisition bodies.
#include "context_policy_fixture.hpp"
#include <cassert>
namespace cce { namespace runtime {
#include "context_policy.generated.inc"
}}
using namespace cce::runtime;
using namespace secure_dma;

int main() {
    Api api;
    Device device;
    Runtime::Instance()->api = &api;
    EngineMode() = CreateMode::Success;
    EngineCreateCalls() = 0;
    std::shared_ptr<Engine> out;

    // Missing and exact 0 are explicit off decisions, cached per Context.
    for (const char* disabled : {static_cast<const char*>(nullptr), "0"}) {
        if (disabled) setenv("ASCEND_SECURE_MEMCPY", disabled, 1);
        else unsetenv("ASCEND_SECURE_MEMCPY");
        Context context(&device);
        out = std::make_shared<Engine>();
        assert(context.AcquireSecureDmaEngine(out) == RT_ERROR_NONE && !out);
        setenv("ASCEND_SECURE_MEMCPY", "1", 1);
        assert(context.AcquireSecureDmaEngine(out) == RT_ERROR_NONE && !out);
        assert(EngineCreateCalls() == 0);
    }

    // Every other set value must fail closed, cache refusal, and never create an Engine.
    for (const char* invalid : {"", "true", "yes", "01", "1 ", " 1", "2", "false"}) {
        setenv("ASCEND_SECURE_MEMCPY", invalid, 1);
        Context context(&device);
        out = std::make_shared<Engine>();
        assert(context.AcquireSecureDmaEngine(out) == RT_ERROR_SECURE_MEMCPY_UNAVAILABLE && !out);
        assert(context.secureDmaAttempted_ && EngineCreateCalls() == 0);
        setenv("ASCEND_SECURE_MEMCPY", "1", 1);
        assert(context.AcquireSecureDmaEngine(out) == RT_ERROR_SECURE_MEMCPY_UNAVAILABLE && !out);
        assert(EngineCreateCalls() == 0);
    }
    const std::string longInvalid(4096, '1');
    setenv("ASCEND_SECURE_MEMCPY", longInvalid.c_str(), 1);
    Context longValue(&device);
    assert(longValue.AcquireSecureDmaEngine(out) == RT_ERROR_SECURE_MEMCPY_UNAVAILABLE && !out);
    assert(EngineCreateCalls() == 0);

    setenv("ASCEND_SECURE_MEMCPY", "1", 1);
    Runtime::Instance()->api = nullptr;
    Context missingApi(&device);
    assert(missingApi.AcquireSecureDmaEngine(out) == RT_ERROR_SECURE_MEMCPY_UNAVAILABLE && !out);
    assert(EngineCreateCalls() == 0);
    Runtime::Instance()->api = &api;
    Context missingDevice(nullptr);
    assert(missingDevice.AcquireSecureDmaEngine(out) == RT_ERROR_SECURE_MEMCPY_UNAVAILABLE && !out);
    assert(EngineCreateCalls() == 0);

    for (auto mode : {CreateMode::ReturnNull, CreateMode::ThrowStandard, CreateMode::ThrowOther}) {
        EngineMode() = mode;
        Context context(&device);
        const unsigned before = EngineCreateCalls();
        assert(context.AcquireSecureDmaEngine(out) == RT_ERROR_SECURE_MEMCPY_UNAVAILABLE && !out);
        assert(EngineCreateCalls() == before + 1);
        EngineMode() = CreateMode::Success;
        assert(context.AcquireSecureDmaEngine(out) == RT_ERROR_SECURE_MEMCPY_UNAVAILABLE && !out);
        assert(EngineCreateCalls() == before + 1);
    }

    EngineMode() = CreateMode::Success;
    Context enabled(&device);
    const unsigned before = EngineCreateCalls();
    assert(enabled.AcquireSecureDmaEngine(out) == RT_ERROR_NONE && out);
    assert(EngineCreateCalls() == before + 1);
    auto cached = out;
    setenv("ASCEND_SECURE_MEMCPY", "typo", 1);
    out.reset();
    assert(enabled.AcquireSecureDmaEngine(out) == RT_ERROR_NONE && out == cached);
    assert(EngineCreateCalls() == before + 1);
    const unsigned shutdowns = EngineShutdownCalls();
    enabled.ShutdownSecureDmaEngine();
    assert(EngineShutdownCalls() == shutdowns + 1);
    out.reset();
    assert(enabled.AcquireSecureDmaEngine(out) == RT_ERROR_SECURE_MEMCPY_UNAVAILABLE && !out);
    assert(EngineCreateCalls() == before + 1);

    Context neverArmed(&device);
    const unsigned beforeNever = EngineCreateCalls();
    neverArmed.ShutdownSecureDmaEngine();
    assert(neverArmed.AcquireSecureDmaEngine(out) == RT_ERROR_SECURE_MEMCPY_UNAVAILABLE && !out);
    assert(EngineCreateCalls() == beforeNever);
}
