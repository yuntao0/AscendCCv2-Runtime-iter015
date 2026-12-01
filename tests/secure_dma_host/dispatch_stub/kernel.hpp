#pragma once
#include "runtime/kernel.h"
namespace cce {
namespace runtime {
class Kernel {
public:
    void SetAicpuKernelType_(std::uint32_t value) { type = value; }
    std::uint32_t type = 0;
};
} // namespace runtime
} // namespace cce
