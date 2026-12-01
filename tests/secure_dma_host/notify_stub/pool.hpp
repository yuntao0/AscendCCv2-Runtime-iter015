#pragma once
#include "base.hpp"
namespace cce {
namespace runtime {
class Bitmap {
public:
    explicit Bitmap(uint32_t) {}
    void OccupyId(int32_t) {}
    void FreeId(int32_t) {}
};
} // namespace runtime
} // namespace cce
