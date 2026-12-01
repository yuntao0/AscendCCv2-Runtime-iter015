/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#include "memory/secure_dma/secure_dma_executor.h"

#include <new>

namespace secure_dma {

ProgressExecutor::~ProgressExecutor() { Shutdown(); }

bool ProgressExecutor::Start(const std::size_t workers)
{
    std::lock_guard<std::mutex> lifecycleLock(lifecycleMutex_);
    std::unique_lock<std::mutex> lock(mutex_);
    if ((workers == 0U) || accepting_ || stopping_) {
        return false;
    }

    /* Hold admission closed and the queue lock until every worker has been created. */
    try {
        workers_.reserve(workers);
        for (std::size_t i = 0U; i < workers; ++i) {
            workers_.emplace_back(&ProgressExecutor::Worker, this);
        }
    } catch (...) {
        stopping_ = true;
        lock.unlock();
        changed_.notify_all();
        JoinWorkers();
        lock.lock();
        stopping_ = false;
        return false;
    }
    accepting_ = true;
    return true;
}

bool ProgressExecutor::Enqueue(std::shared_ptr<ProgressTask> task)
{
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!accepting_ || !task) {
            return false;
        }
        /* Running jobs stay in the list, so a duplicate cannot bypass the per-task execution guard. */
        for (const auto& job : jobs_) {
            if (job.task.get() == task.get()) {
                return false;
            }
        }
        try {
            /* Keep the argument's reference until after unlocking, including an allocation failure. */
            jobs_.push_back(Job{task});
        } catch (const std::bad_alloc&) {
            return false;
        }
    }
    changed_.notify_one();
    return true;
}

void ProgressExecutor::Wake()
{
    {
        std::lock_guard<std::mutex> lock(mutex_);
        ++wakeGeneration_;
        const auto now = Clock::now();
        for (auto& job : jobs_) {
            job.nextAttempt = now;
        }
    }
    changed_.notify_all();
}

void ProgressExecutor::Shutdown()
{
    std::lock_guard<std::mutex> lifecycleLock(lifecycleMutex_);
    {
        std::lock_guard<std::mutex> lock(mutex_);
        accepting_ = false;
        stopping_ = true;
    }
    changed_.notify_all();
    JoinWorkers();
}

void ProgressExecutor::JoinWorkers()
{
    for (auto& worker : workers_) {
        worker.join();
    }
    workers_.clear();
}

void ProgressExecutor::Worker()
{
    constexpr auto peerRetryDelay = std::chrono::microseconds(20);
    std::unique_lock<std::mutex> lock(mutex_);
    for (;;) {
        auto selected = jobs_.end();
        auto earliest = Clock::time_point::max();
        const auto now = Clock::now();
        for (auto job = jobs_.begin(); job != jobs_.end(); ++job) {
            if (job->running) {
                continue;
            }
            if (job->nextAttempt <= now) {
                selected = job;
                break;
            }
            if (job->nextAttempt < earliest) {
                earliest = job->nextAttempt;
            }
        }

        if (selected == jobs_.end()) {
            if (stopping_ && jobs_.empty()) {
                return;
            }
            if (earliest == Clock::time_point::max()) {
                changed_.wait(lock);
            } else {
                changed_.wait_until(lock, earliest);
            }
            continue;
        }

        selected->running = true;
        auto task = selected->task;
        const auto generation = wakeGeneration_;
        lock.unlock();
        const bool complete = task->Step();
        const bool waiting = !complete && task->Waiting();
        lock.lock();
        if (complete) {
            jobs_.erase(selected);
        } else {
            selected->running = false;
            /* A wake during Step must survive the task's transition back into the waiting queue. */
            selected->nextAttempt = Clock::now();
            if (waiting && (generation == wakeGeneration_)) {
                selected->nextAttempt += peerRetryDelay;
            }
            /* Rotate after Step so requests admitted while it ran get their turn first. No allocation. */
            jobs_.splice(jobs_.end(), jobs_, selected);
        }
        lock.unlock();
        changed_.notify_all();
        /* Do not retain a completed request while idle, or run its destructor under the queue lock. */
        task.reset();
        lock.lock();
    }
}

} // namespace secure_dma
