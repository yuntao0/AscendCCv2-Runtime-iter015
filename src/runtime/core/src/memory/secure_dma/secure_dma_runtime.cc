/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#include "memory/secure_dma/secure_dma_runtime.h"

#include <cstdlib>
#include <cstring>
#include <vector>

#include "base.hpp"
#include "api.hpp"
#include "kernel.hpp"
#include "memory/secure_dma/secure_dma_log.h"

namespace secure_dma {
namespace {
// Exported symbol, KernelBase name, NodeDef op and op-info entry must match for each variant.
constexpr const char* kAicpuSoName = "libaicpu_kernels.so";
constexpr const char* kFastOperatorNames[] = {"SecureDmaSmallEager", "SecureDmaSmallGraph", "SecureDmaLarge"};
constexpr const char* kProfileOperatorNames[] = {
    "SecureDmaSmallEagerProfile", "SecureDmaSmallGraphProfile", "SecureDmaLargeProfile"};
constexpr const char* kOperatorEnv = "ASCEND_SECURE_DMA_OPERATOR";
constexpr const char* kArgsAttrName = "scc_dma_args";
constexpr const char* kAicpuSoPathEnv = "SECURE_AICPU_SO_PATH";
// Host deadline includes the 28-second Device watchdog plus a two-second margin.
constexpr std::uint32_t kWatchdogMs = 28000U;
constexpr std::uint32_t kWatchdogMarginMs = 2000U;
} // namespace

std::uint32_t HostCompletionBudgetMs()
{
    // Expiry retires Host work; it never permits freeing an unproven Device target.
    return kWatchdogMs + kWatchdogMarginMs;
}

/* ------------------------------------------------------------------------------------- dispatch */

Dispatch::Dispatch(cce::runtime::Api& api) : api_(api) {}

Dispatch::~Dispatch()
{
    if (binary_ != nullptr) {
        (void)api_.BinaryUnLoad(binary_);
        binary_ = nullptr;
    }
}

std::int32_t Dispatch::Arm()
{
    if (armed_) {
        return kStatusOk;
    }

    static_assert(
        sizeof(kFastOperatorNames) / sizeof(kFastOperatorNames[0]) == kOperatorCount, "fast operator manifest size");
    static_assert(
        sizeof(kProfileOperatorNames) / sizeof(kProfileOperatorNames[0]) == kOperatorCount,
        "profile operator manifest size");
    const char* const variant = std::getenv(kOperatorEnv);
    const char* const* names = kFastOperatorNames;
    if (variant != nullptr && std::strcmp(variant, "fast") != 0) {
        if (std::strcmp(variant, "profile") != 0) {
            RT_LOG(RT_LOG_ERROR, "Invalid %s=%s; expected fast or profile.", kOperatorEnv, variant);
            LogFailure(0U, "operator-select", kStatusBadArgs, "ASCEND_SECURE_DMA_OPERATOR must be fast or profile");
            return kStatusBadArgs;
        }
        names = kProfileOperatorNames;
    }
    for (std::uint32_t i = 0U; i < kOperatorCount; ++i) {
        operatorNames_[i] = names[i];
    }

    // Both deployment modes use the same three frozen names and official scheduler.
    const char* const soPath = std::getenv(kAicpuSoPathEnv);
    if (soPath == nullptr) {
        armed_ = true;
        sideLoaded_ = false;
        RT_LOG(
            RT_LOG_INFO, "Secure DMA uses the platform AICPU kernels package. Set %s to side load its library.",
            kAicpuSoPathEnv);
        for (const auto name : operatorNames_) {
            LogOperator(variant == nullptr ? "fast" : variant, name, false);
        }
        return kStatusOk;
    }

    rtLoadBinaryOption_t option = {};
    option.optionId = RT_LOAD_BINARY_OPT_CPU_KERNEL_MODE;
    option.value.cpuKernelMode = 1;
    rtLoadBinaryConfig_t config = {};
    config.options = &option;
    config.numOpt = 1U;

    rtError_t error = api_.BinaryLoadFromFile(soPath, &config, &binary_);
    if ((error != RT_ERROR_NONE) || (binary_ == nullptr)) {
        RT_LOG(
            RT_LOG_ERROR, "Secure DMA could not load the AICPU binary from %s, retCode=%#x.", soPath,
            static_cast<uint32_t>(error));
        binary_ = nullptr;
        return kStatusBadArgs;
    }

    for (std::uint32_t i = 0U; i < kOperatorCount; ++i) {
        const auto operatorName = operatorNames_[i];
        rtFuncHandle funcHandle = nullptr;
        error = api_.RegisterCpuFunc(binary_, operatorName, operatorName, &funcHandle);
        if ((error != RT_ERROR_NONE) || (funcHandle == nullptr)) {
            RT_LOG(
                RT_LOG_ERROR, "Secure DMA could not register %s from %s, retCode=%#x.", operatorName, soPath,
                static_cast<uint32_t>(error));
            (void)api_.BinaryUnLoad(binary_);
            binary_ = nullptr;
            return kStatusBadArgs;
        }
        kernels_[i] = static_cast<cce::runtime::Kernel*>(funcHandle);
        /*
         * Registration hard codes the custom kernel type; this operator is a built in one whichever way it got
         * here, and the type decides which scheduler serves it. Leaving it custom would send a built in operator
         * to aicpu_cust_schedule, where the entry symbol is not registered.
         */
        kernels_[i]->SetAicpuKernelType_(static_cast<uint32_t>(KERNEL_TYPE_AICPU));
    }
    armed_ = true;
    sideLoaded_ = true;
    RT_LOG(RT_LOG_INFO, "Secure DMA registered all three AICPU operators from %s.", soPath);
    for (const auto name : operatorNames_) {
        LogOperator(variant == nullptr ? "fast" : variant, name, true);
    }
    return kStatusOk;
}

std::int32_t Dispatch::SubmitOperator(
    cce::runtime::Stream* const stream, const std::uint64_t anchorAddr, OperatorKind kind)
{
    const auto index = static_cast<unsigned>(kind);
    if (index >= kOperatorCount) {
        return kStatusBadArgs;
    }
    const auto operatorName = operatorNames_[index];
    auto* kernel = kernels_[index];
    if ((stream == nullptr) || !armed_ || (anchorAddr == 0U) || (sideLoaded_ && (kernel == nullptr))) {
        return kStatusBadArgs;
    }

    // Official wire: packed 20B AicpuParamHead, u32 NodeDef length, then NodeDef.
    // ioAddrNum stays zero; the 16B scc_dma_args attribute carries the anchor.
    // Both builtin and side-loaded launches send this complete buffer.
    struct AicpuParamHead {
        std::uint32_t length;
        std::uint32_t ioAddrNum;
        std::uint32_t extInfoLength;
        std::uint64_t extInfoAddr;
    } __attribute__((packed));
    static_assert(sizeof(AicpuParamHead) == 20U, "AicpuParamHead must match the framework's layout");

    // Hand-encode protobuf fields to avoid a Runtime dependency on framework protobuf types.
    std::vector<std::uint8_t> attrValue;
    attrValue.push_back(static_cast<std::uint8_t>((2U << 3) | 2U));
    attrValue.push_back(16U);
    for (std::size_t i = 0U; i < 8U; ++i) {
        attrValue.push_back(static_cast<std::uint8_t>((anchorAddr >> (8U * i)) & 0xFFU));
    }
    attrValue.insert(attrValue.end(), 8U, 0U); // Reserved second wire address.
    std::vector<std::uint8_t> attrEntry;
    attrEntry.push_back(static_cast<std::uint8_t>((1U << 3) | 2U)); // map key: "scc_dma_args"
    attrEntry.push_back(static_cast<std::uint8_t>(strlen(kArgsAttrName)));
    attrEntry.insert(attrEntry.end(), kArgsAttrName, kArgsAttrName + strlen(kArgsAttrName));
    attrEntry.push_back(static_cast<std::uint8_t>((2U << 3) | 2U)); // map value: bytes
    attrEntry.push_back(static_cast<std::uint8_t>(attrValue.size()));
    attrEntry.insert(attrEntry.end(), attrValue.begin(), attrValue.end());

    std::vector<std::uint8_t> nodeDef;
    nodeDef.push_back(static_cast<std::uint8_t>((2U << 3) | 2U)); // field 2 (op), wire type 2
    nodeDef.push_back(static_cast<std::uint8_t>(strlen(operatorName)));
    nodeDef.insert(nodeDef.end(), operatorName, operatorName + strlen(operatorName));
    nodeDef.push_back(static_cast<std::uint8_t>((3U << 3) | 2U)); // field 3 (attrs), wire type 2
    nodeDef.push_back(static_cast<std::uint8_t>(attrEntry.size()));
    nodeDef.insert(nodeDef.end(), attrEntry.begin(), attrEntry.end());

    struct Payload {
        AicpuParamHead head;
        std::uint32_t nodeDefLength;
    } __attribute__((packed)) payload{};
    const std::uint32_t total = static_cast<std::uint32_t>(sizeof(Payload) + nodeDef.size());
    std::vector<std::uint8_t> param(total, 0U);
    payload.head.length = total;
    payload.head.ioAddrNum = 0U;
    payload.head.extInfoAddr = 0U;
    payload.head.extInfoLength = 0U;
    payload.nodeDefLength = static_cast<std::uint32_t>(nodeDef.size());
    std::memcpy(param.data(), &payload, sizeof(payload));
    std::memcpy(param.data() + sizeof(payload), nodeDef.data(), nodeDef.size());

    /*
     * RT_KERNEL_DEFAULT, not RT_KERNEL_CUSTOM_AICPU: this is a built in operator served by aicpu_schedule
     * (D2.1.1). The flag and the .json's opKernelLib must agree -- a mismatch loads the artifact and then
     * fails to find the operator, which reaches the host as an unexplained 507018.
     */
    rtArgsEx_t argsEx = {};
    argsEx.args = param.data();
    argsEx.argsSize = static_cast<uint32_t>(param.size());

    rtError_t error = RT_ERROR_NONE;
    if (sideLoaded_) {
        rtCpuKernelArgs_t cpuArgs = {};
        cpuArgs.baseArgs.args = param.data();
        cpuArgs.baseArgs.argsSize = static_cast<uint32_t>(param.size());
        cpuArgs.cpuParamHeadOffset = 0U;
        RtArgsWithType argsWithType = {};
        argsWithType.type = RT_ARGS_CPU_EX;
        argsWithType.args.cpuArgsInfo = &cpuArgs;
        error = api_.LaunchKernelV2(kernel, 1U, &argsWithType, stream, nullptr);
    } else {
        const rtKernelLaunchNames_t launchNames = {kAicpuSoName, operatorName, operatorName};
        error = api_.CpuKernelLaunch(&launchNames, 1U, &argsEx, stream, RT_KERNEL_DEFAULT);
    }
    if (error != RT_ERROR_NONE) {
        RT_LOG(
            RT_LOG_ERROR, "Secure DMA could not submit %s, retCode=%#x.", operatorName, static_cast<uint32_t>(error));
        return kStatusInternal;
    }
    return kStatusOk;
}
} // namespace secure_dma
