// Copyright (c) 2026 Huawei Technologies Co., Ltd.
#ifndef SECURE_DMA_SMALL_EAGER_H
#define SECURE_DMA_SMALL_EAGER_H
#include "runtime/base.h"
#include "memory/secure_dma/secure_dma_runtime.h"
#include "memory/secure_dma/secure_dma_executor.h"
#include <vector>
namespace secure_dma {
struct EagerSmallLogContext {
    std::uint64_t serial = 0, bytes = 0;
    std::uint32_t device = 0;
    std::uintptr_t context = 0;
    std::int32_t stream = -1;
    bool synchronous = false;
};
class EagerSmallRequest;
class EagerSmallQueue final {
public:
    EagerSmallQueue(cce::runtime::Driver*, std::uint32_t, const Key&, Dispatch&, ProgressExecutor&, std::mutex&);
    ~EagerSmallQueue();
    rtError_t Copy(const TransferPlan&, cce::runtime::Stream*, const EagerSmallLogContext&);
    void Shutdown();

private:
    cce::runtime::Driver* driver_;
    std::uint32_t deviceId_;
    Key key_;
    Dispatch& dispatch_;
    ProgressExecutor& executor_;
    std::mutex& submissionMutex_;
    bool closed_ = false;
    std::vector<std::weak_ptr<EagerSmallRequest>> requests_;
};
} // namespace secure_dma
#endif
