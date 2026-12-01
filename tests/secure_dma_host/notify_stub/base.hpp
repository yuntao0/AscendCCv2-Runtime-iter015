#pragma once
#include <cstdint>
#include <mutex>
using rtError_t = int32_t;
constexpr rtError_t RT_ERROR_NONE = 0, RT_ERROR_INVALID_VALUE = 1, RT_ERROR_SUBSCRIBE_STREAM = 2,
                    RT_ERROR_SUBSCRIBE_THREAD = 3, RT_ERROR_NOTIFY_NEW = 4;
constexpr uint32_t RT_THREAD_GROUP_ID_MAX = 1024, RT_NOTIFY_DEFAULT = 0;
namespace cce {
namespace runtime {
class NoCopy {
public:
    virtual ~NoCopy() = default;
};
} // namespace runtime
} // namespace cce
