/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#ifndef CCE_RUNTIME_SECURE_DMA_EXECUTOR_H
#define CCE_RUNTIME_SECURE_DMA_EXECUTOR_H

#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <list>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

namespace secure_dma {

class ProgressTask {
public:
    virtual ~ProgressTask() = default;

    /* Advance a bounded amount of work without waiting for the peer. True means safe to retire. */
    virtual bool Step() = 0;

    /* Called after an incomplete Step, on the same worker. Both methods must return without throwing. */
    virtual bool Waiting() const = 0;
};

class ProgressExecutor {
public:
    ProgressExecutor() = default;
    ~ProgressExecutor();
    ProgressExecutor(const ProgressExecutor&) = delete;
    ProgressExecutor& operator=(const ProgressExecutor&) = delete;

    /* Start once. Zero workers, an already started/stopped executor, or a launch failure returns false. */
    bool Start(std::size_t workers = 2U);

    /* Retain a task until Step completes. Reject null, duplicate, allocation failure, and stopped admission. */
    bool Enqueue(std::shared_ptr<ProgressTask> task);

    /* Make waiting tasks eligible now; a task already executing is never run concurrently. */
    void Wake();

    /* Close admission and drain, then join. Call from the owner, never from a task's worker. */
    void Shutdown();

private:
    using Clock = std::chrono::steady_clock;

    struct Job {
        std::shared_ptr<ProgressTask> task;
        Clock::time_point nextAttempt = Clock::time_point::min();
        bool running = false;
    };

    void Worker();
    void JoinWorkers();

    std::mutex lifecycleMutex_;
    std::mutex mutex_;
    std::condition_variable changed_;
    std::list<Job> jobs_;
    std::vector<std::thread> workers_;
    std::uint64_t wakeGeneration_ = 0U;
    bool accepting_ = false;
    bool stopping_ = false;
};

} // namespace secure_dma

#endif // CCE_RUNTIME_SECURE_DMA_EXECUTOR_H
