#pragma once
// Use production argument types; only the device/loader boundary is simulated.
#include "args_inner.h"
#include "kernel.hpp"
#include <string>
#include <vector>
namespace cce {
namespace runtime {
class Program {};
class Stream {};
class Api {
public:
    rtError_t BinaryLoadFromFile(const char*, const rtLoadBinaryConfig_t*, Program**);
    rtError_t RegisterCpuFunc(rtBinHandle, const char*, const char*, rtFuncHandle*);
    rtError_t BinaryUnLoad(Program*);
    rtError_t LaunchKernelV2(Kernel*, std::uint32_t, const RtArgsWithType*, Stream*, const rtKernelLaunchCfg_t*);
    rtError_t CpuKernelLaunch(const rtKernelLaunchNames_t*, std::uint32_t, const rtArgsEx_t*, Stream*, std::uint32_t);
    bool failLoad = false, missingProfile = false, failLaunch = false;
    unsigned loads = 0, registrations = 0, unloads = 0, launches = 0;
    std::string loadedPath, functionName, opName, soName;
    std::vector<std::uint8_t> payload;
    Program program;
    Kernel kernel;
    Kernel registeredKernels[3];
    std::string registeredNames[3];
};
} // namespace runtime
} // namespace cce
