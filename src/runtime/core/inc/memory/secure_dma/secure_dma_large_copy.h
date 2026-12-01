// Copyright (c) 2026 Huawei Technologies Co., Ltd.
#ifndef CCE_RUNTIME_SECURE_DMA_LARGE_COPY_H
#define CCE_RUNTIME_SECURE_DMA_LARGE_COPY_H
#include "runtime/base.h"
#include "memory/secure_dma/secure_dma_runtime.h"
#include "memory/secure_dma/secure_dma_executor.h"
#include "memory/secure_dma/secure_dma_log.h"
#include <vector>
namespace cce {
namespace runtime {
class CaptureModel;
}
} // namespace cce
namespace secure_dma {
class LargeCopyRequest;
// Eager requests own their slots until completion; captured nodes retain them with the graph.
class LargeCopyQueue {
public:
    LargeCopyQueue(
        cce::runtime::Driver* driver, uint32_t deviceId, const Key& key, Dispatch& dispatch,
        ProgressExecutor& computeExecutor, ProgressExecutor& transportExecutor, size_t cryptoWorkers);
    ~LargeCopyQueue();
    rtError_t Copy(
        const TransferPlan& plan, cce::runtime::Stream* stream, uint64_t sliceBytes, const CopyLogContext& log,
        cce::runtime::CaptureModel* model = nullptr);
    void Shutdown();

private:
    cce::runtime::Driver* driver_;
    uint32_t deviceId_;
    Key key_;
    Dispatch& dispatch_;
    ProgressExecutor& computeExecutor_;
    ProgressExecutor& transportExecutor_;
    const size_t cryptoWorkers_;
    std::mutex admissionMutex_; // Serializes ticket order with native task order; Shutdown never holds it.
    std::mutex mutex_;
    bool closed_ = false;
    std::vector<std::weak_ptr<LargeCopyRequest>> requests_;
};
} // namespace secure_dma
#endif
