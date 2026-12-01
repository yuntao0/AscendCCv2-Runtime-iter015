#pragma once
#include "base.hpp"
#include <atomic>
namespace cce {
namespace runtime {
class Notify {
public:
    static std::atomic<unsigned> setups;
    static bool failSetup;
    Notify(uint32_t dev, uint32_t tsId) : device(dev), ts(tsId) {}
    uint32_t device, ts, flag = UINT32_MAX;
    void SetNotifyFlag(uint32_t value) { flag = value; }
    rtError_t Setup()
    {
        ++setups;
        return failSetup ? 91 : RT_ERROR_NONE;
    }
};
} // namespace runtime
} // namespace cce
