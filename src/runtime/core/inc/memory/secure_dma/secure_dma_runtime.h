/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#ifndef CCE_RUNTIME_SECURE_DMA_RUNTIME_H
#define CCE_RUNTIME_SECURE_DMA_RUNTIME_H

#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>

#include "memory/secure_dma/secure_dma_crypto.h"
#include "memory/secure_dma/secure_dma_key.h"
#include "memory/secure_dma/secure_dma_protocol.h"
#include "memory/secure_dma/secure_dma_transfer.h"

namespace cce {
namespace runtime {
class Api;
class Device;
class Driver;
class Kernel;
class Program;
class Stream;
} // namespace runtime
} // namespace cce

namespace secure_dma {
// Internal Driver transport only. Calling public memcpy APIs here would recurse
// into secure routing. Keep Driver's default device-id selection so both H2D
// and D2H use the supported synchronous transport path.
class RuntimeTransport {
public:
    RuntimeTransport(cce::runtime::Driver* driver, std::uint64_t serial);
    bool ToDevice(std::uint64_t deviceAddr, const void* hostSource, std::size_t length);
    bool FromDevice(void* hostDest, std::uint64_t deviceAddr, std::size_t length);

private:
    cce::runtime::Driver* driver_;
    std::uint64_t serial_;
};

// Explicit Host-selected operator; no descriptor-driven protocol selection.
enum class OperatorKind : std::uint32_t { kSmallEager = 0U, kSmallGraph = 1U, kLarge = 2U };
class Dispatch {
public:
    explicit Dispatch(cce::runtime::Api& api);
    ~Dispatch();
    Dispatch(const Dispatch&) = delete;
    Dispatch& operator=(const Dispatch&) = delete;

    // Freeze ASCEND_SECURE_DMA_OPERATOR (fast/profile) while the Context arms the secure path.
    std::int32_t Arm();

    // Secure copies require David value-wait support in the online-host run mode.
    bool SupportsSecureCopy(cce::runtime::Stream* stream) const;
    std::int32_t SubmitValueWait(cce::runtime::Stream* stream, std::uint64_t address, std::uint64_t value);
    /*
     * Submit the selected operator with the official scc_dma_args bytes attribute.
     *
     * `anchorAddr` names the descriptor selected by OperatorKind. The second wire
     * address is reserved and emitted as zero. Everything else is carried by the descriptor.
     */
    std::int32_t SubmitOperator(cce::runtime::Stream* stream, std::uint64_t anchorAddr, OperatorKind kind);

private:
    static constexpr std::uint32_t kOperatorCount = 3U;
    cce::runtime::Api& api_;
    cce::runtime::Kernel* kernels_[kOperatorCount] = {};
    cce::runtime::Program* binary_ = nullptr;
    const char* operatorNames_[kOperatorCount] = {};
    bool armed_ = false;
    /* True when the artifact was side loaded rather than resolved from the platform package. */
    bool sideLoaded_ = false;
};

// Host completion timeout. Timeout never authorizes reusing an unproven Device allocation.
std::uint32_t HostCompletionBudgetMs();
} // namespace secure_dma
#endif
