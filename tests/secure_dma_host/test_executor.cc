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

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <functional>
#include <iostream>
#include <limits>
#include <mutex>
#include <new>
#include <set>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace allocation_failure {
thread_local bool failNext = false;
}

/* Exercise the real list-allocation failure path without adding a test hook to the executor. */
void* operator new(const std::size_t size)
{
    if (allocation_failure::failNext) {
        allocation_failure::failNext = false;
        throw std::bad_alloc();
    }
    if (void* memory = std::malloc(size == 0U ? 1U : size)) {
        return memory;
    }
    throw std::bad_alloc();
}

void operator delete(void* memory) noexcept { std::free(memory); }

void operator delete(void* memory, std::size_t) noexcept { std::free(memory); }

namespace {
using secure_dma::ProgressExecutor;
using secure_dma::ProgressTask;
using Clock = std::chrono::steady_clock;

#define CHECK(condition)                          \
    do {                                          \
        if (!(condition)) {                       \
            throw std::runtime_error(#condition); \
        }                                         \
    } while (false)

class Latch {
public:
    void Add()
    {
        std::lock_guard<std::mutex> lock(mutex_);
        ++count_;
        changed_.notify_all();
    }

    bool Wait(int target = 1)
    {
        std::unique_lock<std::mutex> lock(mutex_);
        return changed_.wait_for(lock, std::chrono::seconds(3), [&] { return count_ >= target; });
    }

    int Count()
    {
        std::lock_guard<std::mutex> lock(mutex_);
        return count_;
    }

private:
    std::mutex mutex_;
    std::condition_variable changed_;
    int count_ = 0;
};

class Gate {
public:
    void Open()
    {
        std::lock_guard<std::mutex> lock(mutex_);
        open_ = true;
        changed_.notify_all();
    }

    void Wait()
    {
        std::unique_lock<std::mutex> lock(mutex_);
        changed_.wait(lock, [&] { return open_; });
    }

private:
    std::mutex mutex_;
    std::condition_variable changed_;
    bool open_ = false;
};

class OnExit {
public:
    explicit OnExit(std::function<void()> action) : action_(std::move(action)) {}
    ~OnExit() { action_(); }

private:
    std::function<void()> action_;
};

class FunctionTask : public ProgressTask {
public:
    explicit FunctionTask(
        std::function<bool()> step, std::function<bool()> waiting = [] { return false; },
        std::function<void()> released = [] {})
        : step_(std::move(step)), waiting_(std::move(waiting)), released_(std::move(released))
    {}
    ~FunctionTask() override { released_(); }
    bool Step() override { return step_(); }
    bool Waiting() const override { return waiting_(); }

private:
    std::function<bool()> step_;
    std::function<bool()> waiting_;
    std::function<void()> released_;
};

void EmptyIdleWakeAndAdmission()
{
    Latch completed;
    ProgressExecutor executor;
    CHECK(!executor.Enqueue(std::make_shared<FunctionTask>([] { return true; })));
    executor.Wake();
    CHECK(!executor.Start(0U));
    CHECK(executor.Start(1U));
    CHECK(!executor.Start(1U));
    CHECK(!executor.Enqueue(nullptr));
    for (int round = 1; round <= 2; ++round) {
        executor.Wake();
        CHECK(executor.Enqueue(std::make_shared<FunctionTask>([&] {
            completed.Add();
            return true;
        })));
        CHECK(completed.Wait(round));
    }
    executor.Shutdown();
    executor.Shutdown();
    CHECK(!executor.Start());
    CHECK(!executor.Enqueue(std::make_shared<FunctionTask>([] { return true; })));
}

void BlockedRequestDoesNotStarveReadyRequest()
{
    std::atomic<bool> peerReady{false};
    Latch blockedStepped;
    Latch blockedCompleted;
    Latch readyCompleted;
    ProgressExecutor executor;
    OnExit release([&] {
        peerReady = true;
        executor.Wake();
    });
    CHECK(executor.Start(1U));
    CHECK(executor.Enqueue(
        std::make_shared<FunctionTask>(
            [&] {
                blockedStepped.Add();
                if (!peerReady.load()) {
                    return false;
                }
                blockedCompleted.Add();
                return true;
            },
            [] { return true; })));
    CHECK(blockedStepped.Wait());
    CHECK(executor.Enqueue(std::make_shared<FunctionTask>([&] {
        readyCompleted.Add();
        return true;
    })));
    CHECK(readyCompleted.Wait());
    CHECK(blockedCompleted.Count() == 0);
    peerReady = true;
    executor.Wake();
    executor.Shutdown();
    CHECK(blockedCompleted.Count() == 1);
}

void ReadyRequestsRunRoundRobin()
{
    Latch firstEntered;
    Gate releaseFirst;
    std::vector<std::string> order;
    int firstSteps = 0;
    int aSteps = 0;
    int bSteps = 0;
    ProgressExecutor executor;
    OnExit release([&] { releaseFirst.Open(); });
    CHECK(executor.Start(1U));
    CHECK(executor.Enqueue(std::make_shared<FunctionTask>([&] {
        order.push_back("f" + std::to_string(++firstSteps));
        if (firstSteps == 1) {
            firstEntered.Add();
            releaseFirst.Wait();
        }
        return firstSteps == 2;
    })));
    CHECK(firstEntered.Wait());
    CHECK(executor.Enqueue(std::make_shared<FunctionTask>([&] {
        order.push_back("a" + std::to_string(++aSteps));
        return aSteps == 2;
    })));
    CHECK(executor.Enqueue(std::make_shared<FunctionTask>([&] {
        order.push_back("b" + std::to_string(++bSteps));
        return bSteps == 2;
    })));
    releaseFirst.Open();
    executor.Shutdown();
    const std::vector<std::string> expected{"f1", "a1", "b1", "f2", "a2", "b2"};
    CHECK(order == expected);
}

void SameTaskIsNeverSteppedConcurrently()
{
    Gate releaseFirst;
    Latch firstEntered;
    Latch probesCompleted;
    std::atomic<int> active{0};
    std::atomic<int> steps{0};
    std::atomic<bool> overlapped{false};
    ProgressExecutor executor;
    OnExit release([&] { releaseFirst.Open(); });
    CHECK(executor.Start(4U));
    auto task = std::make_shared<FunctionTask>([&] {
        if (active.fetch_add(1) != 0) {
            overlapped = true;
        }
        const int step = ++steps;
        if (step == 1) {
            firstEntered.Add();
            releaseFirst.Wait();
        }
        std::this_thread::yield();
        --active;
        return step >= 64;
    });
    CHECK(executor.Enqueue(task));
    CHECK(firstEntered.Wait());
    CHECK(!executor.Enqueue(task));
    for (int i = 0; i < 32; ++i) {
        executor.Wake();
        CHECK(executor.Enqueue(std::make_shared<FunctionTask>([&] {
            probesCompleted.Add();
            return true;
        })));
    }
    CHECK(probesCompleted.Wait(32));
    CHECK(steps == 1);
    releaseFirst.Open();
    executor.Shutdown();
    CHECK(steps == 64);
    CHECK(!overlapped);
}

void WorkerCountIsBoundedAcrossIndependentRequests()
{
    Gate releaseWorkers;
    Latch started;
    Latch completed;
    std::mutex idsMutex;
    std::set<std::thread::id> ids;
    ProgressExecutor executor;
    OnExit release([&] { releaseWorkers.Open(); });
    CHECK(executor.Start());
    for (int i = 0; i < 32; ++i) {
        CHECK(executor.Enqueue(std::make_shared<FunctionTask>([&] {
            {
                std::lock_guard<std::mutex> lock(idsMutex);
                ids.insert(std::this_thread::get_id());
            }
            started.Add();
            releaseWorkers.Wait();
            completed.Add();
            return true;
        })));
    }
    CHECK(started.Wait(2));
    {
        std::lock_guard<std::mutex> lock(idsMutex);
        CHECK(ids.size() == 2U);
    }
    releaseWorkers.Open();
    executor.Shutdown();
    CHECK(completed.Count() == 32);
    CHECK(ids.size() == 2U);
    CHECK(ids.count(std::this_thread::get_id()) == 0U);
}

void CompletionReleasesTaskBeforeShutdown()
{
    Gate allowCompletion;
    Latch entered;
    Latch released;
    ProgressExecutor executor;
    OnExit release([&] { allowCompletion.Open(); });
    CHECK(executor.Start(1U));
    auto task = std::make_shared<FunctionTask>(
        [&] {
            entered.Add();
            allowCompletion.Wait();
            return true;
        },
        [] { return false; }, [&] { released.Add(); });
    std::weak_ptr<ProgressTask> weak = task;
    CHECK(executor.Enqueue(task));
    CHECK(entered.Wait());
    task.reset();
    CHECK(!weak.expired());
    allowCompletion.Open();
    CHECK(released.Wait());
    CHECK(weak.expired());
}

void ShutdownDrainsAndRejectsFurtherSubmissions()
{
    std::atomic<bool> peerReady{false};
    std::atomic<bool> shutdownCompleted{false};
    Latch firstStepped;
    Latch drained;
    Latch admittedCompleted;
    Latch shutdownStarted;
    ProgressExecutor executor;
    OnExit release([&] {
        peerReady = true;
        executor.Wake();
    });
    CHECK(executor.Start(2U));
    auto task = std::make_shared<FunctionTask>(
        [&] {
            firstStepped.Add();
            if (!peerReady.load()) {
                return false;
            }
            drained.Add();
            return true;
        },
        [] { return true; });
    std::weak_ptr<ProgressTask> weak = task;
    CHECK(executor.Enqueue(task));
    task.reset();
    CHECK(firstStepped.Wait());
    std::thread stopper([&] {
        shutdownStarted.Add();
        executor.Shutdown();
        shutdownCompleted = true;
    });
    OnExit join([&] {
        peerReady = true;
        executor.Wake();
        if (stopper.joinable()) {
            stopper.join();
        }
    });
    CHECK(shutdownStarted.Wait());
    int accepted = 0;
    bool rejected = false;
    const auto deadline = Clock::now() + std::chrono::seconds(3);
    while (Clock::now() < deadline) {
        if (!executor.Enqueue(std::make_shared<FunctionTask>([&] {
                admittedCompleted.Add();
                return true;
            }))) {
            rejected = true;
            break;
        }
        ++accepted;
        std::this_thread::yield();
    }
    CHECK(rejected);
    CHECK(!shutdownCompleted);
    CHECK(!weak.expired());
    peerReady = true;
    executor.Wake();
    stopper.join();
    CHECK(shutdownCompleted);
    CHECK(drained.Count() == 1);
    CHECK(admittedCompleted.Count() == accepted);
    CHECK(weak.expired());
    CHECK(!executor.Enqueue(std::make_shared<FunctionTask>([] { return true; })));
}

void FailedStartCanBeRetried()
{
    ProgressExecutor executor;
    CHECK(!executor.Start(std::numeric_limits<std::size_t>::max()));
    CHECK(!executor.Enqueue(std::make_shared<FunctionTask>([] { return true; })));
    CHECK(executor.Start(1U));
    CHECK(executor.Enqueue(std::make_shared<FunctionTask>([] { return true; })));
    executor.Shutdown();
}

void RejectedTaskIsReleasedOutsideQueueLock()
{
    Latch released;
    Latch completed;
    ProgressExecutor executor;
    CHECK(executor.Start(1U));
    auto task = std::make_shared<FunctionTask>(
        [] { return true; }, [] { return false; },
        [&] {
            executor.Wake();
            released.Add();
        });
    std::weak_ptr<ProgressTask> weak = task;
    allocation_failure::failNext = true;
    const bool accepted = executor.Enqueue(std::move(task));
    allocation_failure::failNext = false;
    CHECK(!accepted);
    CHECK(weak.expired());
    CHECK(released.Count() == 1);
    CHECK(executor.Enqueue(std::make_shared<FunctionTask>([&] {
        completed.Add();
        return true;
    })));
    CHECK(completed.Wait());
}

} // namespace

int main()
{
    const std::pair<const char*, void (*)()> tests[] = {
        {"empty idle wake and admission", EmptyIdleWakeAndAdmission},
        {"blocked request does not starve ready request", BlockedRequestDoesNotStarveReadyRequest},
        {"ready requests run round robin", ReadyRequestsRunRoundRobin},
        {"same task is never stepped concurrently", SameTaskIsNeverSteppedConcurrently},
        {"worker count is bounded across independent requests", WorkerCountIsBoundedAcrossIndependentRequests},
        {"completion releases task before shutdown", CompletionReleasesTaskBeforeShutdown},
        {"shutdown drains and rejects further submissions", ShutdownDrainsAndRejectsFurtherSubmissions},
        {"failed start can be retried", FailedStartCanBeRetried},
        {"rejected task is released outside queue lock", RejectedTaskIsReleasedOutsideQueueLock},
    };
    int failures = 0;
    for (const auto& test : tests) {
        try {
            test.second();
            std::cout << "PASS " << test.first << '\n';
        } catch (const std::exception& error) {
            ++failures;
            std::cerr << "FAIL " << test.first << ": " << error.what() << '\n';
        }
    }
    std::cout << (sizeof(tests) / sizeof(tests[0]) - failures) << "/" << sizeof(tests) / sizeof(tests[0])
              << " executor tests passed\n";
    return failures == 0 ? 0 : 1;
}
