#pragma once
#include "base.hpp"
namespace cce {
namespace runtime {
enum class RtOptionalFeatureType { RT_FEATURE_DEVICE_NOTIFY_ONLY };
class Device {
public:
    uint32_t id = 3, ts = 2;
    bool notifyOnly = true;
    uint32_t Id_() const { return id; }
    uint32_t DevGetTsId() const { return ts; }
    bool IsSupportFeature(RtOptionalFeatureType) const { return notifyOnly; }
};
class Stream {
public:
    Device device;
    int32_t id = 7;
    Device* Device_() const { return const_cast<Device*>(&device); }
    int32_t Id_() const { return id; }
};
} // namespace runtime
} // namespace cce
