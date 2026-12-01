#pragma once
#include "drv/driver.hpp"
namespace cce {
namespace runtime {
class Device {
public:
    Device(Driver& driver, std::uint32_t id) : driver_(driver), id_(id) {}
    Driver* Driver_() { return &driver_; }
    std::uint32_t Id_() const { return id_; }
    bool IsDavidPlatform() const { return david; }
    bool david = true;
    rtError_t GetDeviceStatus() const { return RT_ERROR_NONE; }
    bool IsSPM(const void*) const { return false; }

private:
    Driver& driver_;
    std::uint32_t id_;
};
} // namespace runtime
} // namespace cce
