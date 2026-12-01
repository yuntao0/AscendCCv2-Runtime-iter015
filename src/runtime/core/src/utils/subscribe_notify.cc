// Copyright (c) 2026 Huawei Technologies Co., Ltd.
// Licensed under CANN Open Software License Agreement Version 2.0; see LICENSE.
#include "subscribe.hpp"
#include <memory>

namespace cce {
namespace runtime {
rtError_t CbSubscribe::EnsureNotifyByStreamId(const uint32_t devId, const int32_t streamId, Notify** const notify)
{
    if (notify == nullptr) {
        return RT_ERROR_INVALID_VALUE;
    }
    *notify = nullptr;
    const std::lock_guard<std::mutex> lock(subscribeLock_);
    const auto entry = subscribeMapByStreamId_.find(RT_CB_SUBSCRIBE_MK_STREAM_DEV_KEY(devId, streamId));
    if (entry == subscribeMapByStreamId_.end()) {
        return RT_ERROR_SUBSCRIBE_STREAM;
    }
    auto& info = entry->second;
    if (info.stream == nullptr || info.stream->Device_() == nullptr ||
        !info.stream->Device_()->IsSupportFeature(RtOptionalFeatureType::RT_FEATURE_DEVICE_NOTIFY_ONLY)) {
        return RT_ERROR_INVALID_VALUE;
    }
    if (info.u.notify != nullptr) {
        *notify = info.u.notify;
        return RT_ERROR_NONE;
    }
    // Nonblocking callbacks may have subscribed without a notify. Upgrade that live
    // subscription in place; resubscribing could discard reports already in its CQ.
    ThreadIdMapIt thread;
    DevIdTsIdMapIt device;
    StreamMapIt stream;
    if (!CheckExistInThreadMap(info.threadId, info.stream, thread, device, stream)) {
        return RT_ERROR_SUBSCRIBE_THREAD;
    }
    std::unique_ptr<Notify> created(new (std::nothrow) Notify(devId, info.stream->Device_()->DevGetTsId()));
    if (created == nullptr) {
        return RT_ERROR_NOTIFY_NEW;
    }
    created->SetNotifyFlag(RT_NOTIFY_DEFAULT);
    const rtError_t error = created->Setup();
    if (error != RT_ERROR_NONE) {
        return error;
    }
    // Lookups use the stream map; unsubscribe owns destruction via the thread map.
    stream->second.u.notify = created.get();
    info.u.notify = created.release();
    *notify = info.u.notify;
    return RT_ERROR_NONE;
}
} // namespace runtime
} // namespace cce
