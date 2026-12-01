/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#ifndef CCE_RUNTIME_SECURE_DMA_CAPTURE_RESOURCE_H
#define CCE_RUNTIME_SECURE_DMA_CAPTURE_RESOURCE_H
#include <cstddef>

/*
 * Something a captured graph owns on secure DMA's behalf.
 *
 * The graph owns secure-copy buffers without depending on their layout.
 *
 * WHY THE GRAPH HAS TO OWN IT. The descriptor address is frozen into the operator's SQE at capture, so it
 * must outlive every replay and die with the graph; and the graph is the only object with that lifetime.
 * The user's stream cannot serve -- capture records onto an internal stream and the user's stream holds no
 * reference to the graph afterwards (820 1.3.1) -- and the replay stream is chosen afresh on every call and
 * does not exist at capture time (820 1.3.2).
 *
 * Captured resources are reused across non-overlapping replays. Before destroying capture streams, the root
 * graph reports whether device execution is known to have stopped. Unknown completion must preserve
 * the descriptor and both staging buffers. Actual safe freeing follows stream teardown.
 */
namespace cce { namespace runtime { class Stream; } }
namespace secure_dma {
inline bool HostDrivenCaptureShapeSupported(bool hostBoundary, std::size_t streamCount, bool conditional) {
    return !hostBoundary && streamCount == 1U && !conditional;
}
class CaptureResource {
public:
    virtual ~CaptureResource() = default;
    virtual bool RequiresHostActivation() const { return false; }
    virtual bool RequiresExclusiveReplay() const { return false; }
    virtual bool CanActivate() const { return true; }
    virtual bool Activate(cce::runtime::Stream*) { return true; }
    virtual void CancelReplay() {}
    virtual bool RequiresDeviceCompletion() const { return false; }
    virtual void ReleaseCapture(bool executionStopped) { (void)executionStopped; }
};
}  // namespace secure_dma

#endif  // CCE_RUNTIME_SECURE_DMA_CAPTURE_RESOURCE_H
