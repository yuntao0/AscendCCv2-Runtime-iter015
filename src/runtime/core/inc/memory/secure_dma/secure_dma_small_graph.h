// Copyright (c) 2026 Huawei Technologies Co., Ltd.
#ifndef SECURE_DMA_SMALL_GRAPH_H
#define SECURE_DMA_SMALL_GRAPH_H
#include "runtime/base.h"
#include "memory/secure_dma/secure_dma_runtime.h"
#include "memory/secure_dma/secure_dma_executor.h"
#include "memory/secure_dma/secure_dma_log.h"
#include <vector>
namespace cce { namespace runtime { class CaptureModel; } }
namespace secure_dma {
class SmallGraphRequest;
class SmallGraphQueue {
public:
    SmallGraphQueue(cce::runtime::Driver* driver, uint32_t deviceId, const Key& key, Dispatch& dispatch,
               ProgressExecutor& executor, std::mutex& submissionMutex);
    ~SmallGraphQueue();
    rtError_t Copy(const TransferPlan& plan, cce::runtime::Stream* stream, cce::runtime::CaptureModel* model,
                   const CopyLogContext& log);
    void Shutdown();
private:
    cce::runtime::Driver* driver_;
    uint32_t deviceId_;
    Key key_;
    Dispatch& dispatch_;
    ProgressExecutor& executor_;
    std::mutex& mutex_;
    bool closed_ = false;
    std::vector<std::weak_ptr<SmallGraphRequest>> requests_;
};
}
#endif
