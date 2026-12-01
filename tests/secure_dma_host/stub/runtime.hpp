#pragma once
#include "runtime/base.h"
namespace cce {
namespace runtime {
class Runtime {
public:
    static Runtime* Instance()
    {
        static Runtime runtime;
        return &runtime;
    }
    bool isRK3588HostCpu() const { return rk3588; }
    bool rk3588 = false;
    bool stars = true;
    bool ub = true;
    bool GetConnectUbFlag() const { return ub; }
    bool ChipIsHaveStars() const { return stars; }
    rtChipType_t GetChipType() const { return 0; }
};
} // namespace runtime
} // namespace cce
