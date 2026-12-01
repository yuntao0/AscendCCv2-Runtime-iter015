#pragma once
#include <cstdint>
using rtError_t = std::int32_t;
using rtChipType_t = std::uint32_t;
constexpr rtError_t RT_ERROR_NONE = 0;
constexpr rtError_t RT_ERROR_INVALID_VALUE = 1;
constexpr rtError_t RT_ERROR_MEMORY_ALLOCATION = 2;
constexpr rtError_t RT_ERROR_STREAM_NO_CB_REG = 3;
constexpr rtError_t RT_ERROR_SECURE_MEMCPY_UNAVAILABLE = 4;
constexpr rtError_t RT_ERROR_FEATURE_NOT_SUPPORT = 9;
enum rtMemType_t { RT_MEMORY_HBM };
enum rtMemcpyKind_t { RT_MEMCPY_HOST_TO_HOST, RT_MEMCPY_HOST_TO_DEVICE, RT_MEMCPY_DEVICE_TO_HOST,
    RT_MEMCPY_DEVICE_TO_DEVICE, RT_MEMCPY_MANAGED, RT_MEMCPY_ADDR_DEVICE_TO_DEVICE,
    RT_MEMCPY_HOST_TO_DEVICE_EX, RT_MEMCPY_DEVICE_TO_HOST_EX, RT_MEMCPY_DEFAULT, RT_MEMCPY_RESERVED };
enum rtMemLocationType { RT_MEMORY_LOC_HOST, RT_MEMORY_LOC_DEVICE, RT_MEMORY_LOC_UNREGISTERED, RT_MEMORY_LOC_MAX };
struct rtMemLocation { rtMemLocationType type; int id; };
struct rtPtrAttributes_t { rtMemLocation location; };
constexpr std::uint32_t RT_RUN_MODE_ONLINE = 0, RT_RUN_MODE_OFFLINE = 1;

constexpr rtError_t RT_ERROR_STREAM_NOT_COMPLETE = 5, RT_ERROR_EVENT_NOT_COMPLETE = 6;
constexpr rtError_t RT_ERROR_STREAM_SYNC_TIMEOUT = 7, RT_ERROR_EVENT_SYNC_TIMEOUT = 8;
