/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#ifndef CCE_RUNTIME_SECURE_DMA_CRYPTO_H
#define CCE_RUNTIME_SECURE_DMA_CRYPTO_H

#include <cstddef>
#include <cstdint>

#include "memory/secure_dma/secure_dma_protocol.h"

// CTR data plane: independent of transport; no tag or AAD authentication.
namespace secure_dma {
constexpr std::uint32_t kKeyBytes = 32U;

struct Key {
    std::uint8_t bytes[kKeyBytes];
    std::uint32_t valid;
    std::uint32_t fingerprint;
};

class NonceSource {
public:
    virtual ~NonceSource() = default;
    virtual bool Next(std::uint8_t *out) = 0;
};

class HostNonceSource : public NonceSource {
public:
    bool Next(std::uint8_t *out) override;
};

inline std::size_t SecureSlotSize(const std::size_t payloadBytes)
{
    return static_cast<std::size_t>(kSlotHeaderSize) + payloadBytes;
}

std::int32_t SecureSeal(const Key &key, NonceSource &nonces, const void *plain, std::size_t plainLength,
                        void *slot, std::size_t slotCapacity, std::size_t *slotUsed);

// CTR decrypts without authenticating keys, nonce or payload. Format/length errors are rejected.
std::int32_t SecureUnseal(const Key &key, const void *slot, std::size_t slotUsed,
                            void *plain, std::size_t plainLength);

std::uint32_t KeyFingerprint(const std::uint8_t *keyBytes, std::size_t length);
}  // namespace secure_dma

#endif  // CCE_RUNTIME_SECURE_DMA_CRYPTO_H
