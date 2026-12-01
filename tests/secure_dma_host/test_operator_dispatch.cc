#include "api.hpp"
#include "memory/secure_dma/secure_dma_runtime.h"
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <unistd.h>

using namespace secure_dma;
using namespace cce::runtime;
namespace {
constexpr std::uint64_t kAnchor = 0x123456789ABCDEC0ULL;
constexpr const char* kOperatorEnv = "ASCEND_SECURE_DMA_OPERATOR";
constexpr const char* kLibraryEnv = "SECURE_AICPU_SO_PATH";
constexpr rtError_t kLoaderError = -1;

template <class Action> std::string CaptureLog(Action action)
{
    FILE* file = std::tmpfile();
    assert(file);
    std::fflush(stderr);
    const int saved = dup(STDERR_FILENO);
    assert(saved >= 0 && dup2(fileno(file), STDERR_FILENO) >= 0);
    action();
    std::fflush(stderr);
    assert(dup2(saved, STDERR_FILENO) >= 0);
    close(saved);
    std::rewind(file);
    std::string result;
    char buffer[1024];
    std::size_t count;
    while ((count = std::fread(buffer, 1, sizeof(buffer), file)) != 0) { result.append(buffer, count); }
    assert(!std::ferror(file));
    std::fclose(file);
    return result;
}

template <typename T> T Read(const std::vector<std::uint8_t>& bytes, std::size_t offset)
{
    assert(offset + sizeof(T) <= bytes.size());
    T value;
    std::memcpy(&value, bytes.data() + offset, sizeof(T));
    return value;
}

std::string Field(const std::string& bytes, unsigned number)
{
    std::size_t pos = 0;
    while (pos < bytes.size()) {
        const auto tag = static_cast<unsigned char>(bytes[pos++]);
        assert((tag & 7U) == 2U && pos < bytes.size());
        std::size_t length = 0;
        unsigned shift = 0, byte;
        do {
            assert(pos < bytes.size() && shift < 32);
            byte = static_cast<unsigned char>(bytes[pos++]);
            length |= (byte & 127U) << shift;
            shift += 7;
        } while (byte & 128U);
        assert(pos + length <= bytes.size());
        if ((tag >> 3) == number) { return bytes.substr(pos, length); }
        pos += length;
    }
    assert(false && "required protobuf field missing");
    return {};
}

void CheckPayload(const Api& api, const char* expected)
{
    assert(api.functionName == expected && api.opName == expected);
    assert(Read<std::uint32_t>(api.payload, 0) == api.payload.size());
    assert(Read<std::uint32_t>(api.payload, 4) == 0); // official scheduler: no ioAddrs
    assert(Read<std::uint32_t>(api.payload, 8) == 0);
    assert(Read<std::uint64_t>(api.payload, 12) == 0);
    assert(Read<std::uint32_t>(api.payload, 20) == api.payload.size() - 24);
    const std::string node(api.payload.begin() + 24, api.payload.end());
    assert(Field(node, 2) == expected);
    const auto attr = Field(node, 3);
    assert(Field(attr, 1) == "scc_dma_args");
    const auto wire = Field(Field(attr, 2), 2);
    assert(wire.size() == 16);
    const std::vector<std::uint8_t> addresses(wire.begin(), wire.end());
    assert(Read<std::uint64_t>(addresses, 0) == kAnchor);
    assert(Read<std::uint64_t>(addresses, 8) == 0);
}

void CheckSelection(const char* variant, const char* expected, bool sideLoaded, bool info, OperatorKind kind = OperatorKind::kSmallGraph)
{
    if (variant) { setenv(kOperatorEnv, variant, 1); } else { unsetenv(kOperatorEnv); }
    if (sideLoaded) { setenv(kLibraryEnv, "/test/libaicpu_kernels.so", 1); } else { unsetenv(kLibraryEnv); }
    Api api;
    Stream stream;
    {
        Dispatch dispatch(api);
        assert(dispatch.SubmitOperator(&stream, kAnchor, kind) == kStatusBadArgs);
        const auto log = CaptureLog([&] { assert(dispatch.Arm() == kStatusOk); });
        if (info) {
            assert(log.find(std::string("operator=") + (variant ? variant : "fast")) != std::string::npos);
            assert(log.find(std::string("symbol=") + expected) != std::string::npos);
        } else {
            assert(log.empty());
        }
        // A graph replay must continue to use the operator selected while arming its Context.
        setenv(kOperatorEnv, "invalid-after-arm", 1);
        assert(dispatch.Arm() == kStatusOk);
        assert(dispatch.SubmitOperator(nullptr, kAnchor, kind) == kStatusBadArgs);
        assert(dispatch.SubmitOperator(&stream, 0, kind) == kStatusBadArgs);
        assert(dispatch.SubmitOperator(&stream, kAnchor, kind) == kStatusOk);
        CheckPayload(api, expected);
        assert(api.launches == 1 && api.loads == unsigned(sideLoaded));
        assert(api.registrations == 3U * unsigned(sideLoaded));
        if (sideLoaded) {
            assert(api.loadedPath == "/test/libaicpu_kernels.so");
            for (const auto& kernel : api.registeredKernels) { assert(kernel.type == KERNEL_TYPE_AICPU); }
        } else {
            assert(api.soName == "libaicpu_kernels.so");
        }
        api.failLaunch = true;
        assert(dispatch.SubmitOperator(&stream, kAnchor, kind) == kStatusInternal);
        assert(api.launches == 2); // failure must not retry a different operator
    }
    assert(api.unloads == unsigned(sideLoaded));
}

void CheckRejection()
{
    Stream stream;
    for (const auto* invalid : {"", "1", "FAST", "profile ", "other"}) {
        for (bool sideLoaded : {false, true}) {
            setenv(kOperatorEnv, invalid, 1);
            if (sideLoaded) { setenv(kLibraryEnv, "/test/libaicpu_kernels.so", 1); }
            else { unsetenv(kLibraryEnv); }
            Api api;
            Dispatch dispatch(api);
            assert(dispatch.Arm() == kStatusBadArgs);
            assert(dispatch.SubmitOperator(&stream, kAnchor, OperatorKind::kSmallGraph) == kStatusBadArgs);
            assert(api.loads == 0 && api.registrations == 0 && api.launches == 0);
        }
    }
    setenv(kOperatorEnv, "profile", 1);
    for (bool sideLoaded : {false, true}) {
        if (sideLoaded) { setenv(kLibraryEnv, "/test/libaicpu_kernels.so", 1); }
        else { unsetenv(kLibraryEnv); }
        Api api;
        api.missingProfile = true;
        {
            Dispatch dispatch(api);
            if (sideLoaded) {
                assert(dispatch.Arm() == kStatusBadArgs);
                assert(api.registrations == 2 && api.unloads == 1);
                assert(dispatch.SubmitOperator(&stream, kAnchor, OperatorKind::kSmallGraph) == kStatusBadArgs);
                assert(api.launches == 0);
            } else {
                assert(dispatch.Arm() == kStatusOk);
                assert(dispatch.SubmitOperator(&stream, kAnchor, OperatorKind::kSmallGraph) == kStatusInternal);
                assert(api.launches == 1);
                CheckPayload(api, "SecureDmaSmallGraphProfile");
            }
        }
        assert(api.unloads == unsigned(sideLoaded));
    }
    setenv(kLibraryEnv, "/missing/libaicpu_kernels.so", 1);
    Api api;
    api.failLoad = true;
    Dispatch dispatch(api);
    assert(dispatch.Arm() == kStatusBadArgs);
    assert(api.loads == 1 && api.registrations == 0 && api.launches == 0 && api.unloads == 0);
}
} // namespace

rtError_t Api::BinaryLoadFromFile(const char* path, const rtLoadBinaryConfig_t* config, Program** out)
{
    ++loads;
    loadedPath = path;
    assert(config->numOpt == 1 && config->options->optionId == RT_LOAD_BINARY_OPT_CPU_KERNEL_MODE);
    assert(config->options->value.cpuKernelMode == 1);
    if (failLoad) { return kLoaderError; }
    *out = &program;
    return RT_ERROR_NONE;
}
rtError_t Api::RegisterCpuFunc(rtBinHandle binary, const char* function, const char* name, rtFuncHandle* out)
{
    assert(binary == &program);
    ++registrations;
    functionName = function;
    opName = name;
    if (missingProfile && functionName == "SecureDmaSmallGraphProfile") { return kLoaderError; }
    registeredNames[registrations - 1U] = name;
    *out = &registeredKernels[registrations - 1U];
    return RT_ERROR_NONE;
}
rtError_t Api::BinaryUnLoad(Program* binary)
{
    assert(binary == &program);
    ++unloads;
    return RT_ERROR_NONE;
}
rtError_t Api::LaunchKernelV2(Kernel* selected, std::uint32_t blocks, const RtArgsWithType* args,
                             Stream* stream, const rtKernelLaunchCfg_t* config)
{
    assert(blocks == 1 && stream && !config);
    unsigned index = 0;
    while (index < 3U && selected != &registeredKernels[index]) { ++index; }
    assert(index < 3U); functionName = registeredNames[index]; opName = functionName;
    assert(args->type == RT_ARGS_CPU_EX && args->args.cpuArgsInfo->cpuParamHeadOffset == 0);
    const auto& base = args->args.cpuArgsInfo->baseArgs;
    const auto* bytes = static_cast<const std::uint8_t*>(base.args);
    payload.assign(bytes, bytes + base.argsSize);
    ++launches;
    return failLaunch ? kLoaderError : RT_ERROR_NONE;
}
rtError_t Api::CpuKernelLaunch(const rtKernelLaunchNames_t* names, std::uint32_t blocks,
                              const rtArgsEx_t* args, Stream* stream, std::uint32_t flag)
{
    assert(blocks == 1 && stream && flag == RT_KERNEL_DEFAULT);
    soName = names->soName;
    functionName = names->kernelName;
    opName = names->opName;
    const auto* bytes = static_cast<const std::uint8_t*>(args->args);
    payload.assign(bytes, bytes + args->argsSize);
    ++launches;
    return (failLaunch || (missingProfile && functionName == "SecureDmaSmallGraphProfile")) ?
        kLoaderError : RT_ERROR_NONE;
}

int main(int argc, char** argv)
{
    const bool info = argc == 2 && std::string(argv[1]) == "info";
    setenv("ASCEND_SECURE_DMA_LOG", info ? "info" : "error", 1);
    for (bool sideLoaded : {false, true}) {
        CheckSelection("profile", "SecureDmaSmallGraphProfile", sideLoaded, info);
        CheckSelection("profile", "SecureDmaSmallEagerProfile", sideLoaded, info, OperatorKind::kSmallEager);
        CheckSelection("profile", "SecureDmaLargeProfile", sideLoaded, info, OperatorKind::kLarge);
        CheckSelection("fast", "SecureDmaSmallGraph", sideLoaded, info);
        CheckSelection("fast", "SecureDmaSmallEager", sideLoaded, info, OperatorKind::kSmallEager);
        CheckSelection("fast", "SecureDmaLarge", sideLoaded, info, OperatorKind::kLarge);
        CheckSelection(nullptr, "SecureDmaSmallGraph", sideLoaded, info);
    }
    CheckRejection();
}
