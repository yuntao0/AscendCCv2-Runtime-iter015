/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#include "memory/secure_dma/secure_dma_key.h"

#include <cstdlib>

#include "base.hpp"

#include "memory/secure_dma/secure_dma_log.h"

namespace secure_dma {
namespace {
constexpr std::size_t kHexCharacters = kKeyBytes * 2U;

/* -1 for anything that is not a hexadecimal digit, so the caller can reject without a second pass. */
int HexValue(const char c)
{
    if ((c >= '0') && (c <= '9')) { return c - '0'; }
    if ((c >= 'a') && (c <= 'f')) { return (c - 'a') + 10; }
    if ((c >= 'A') && (c <= 'F')) { return (c - 'A') + 10; }
    return -1;
}

void Wipe(Key &key)
{
    /* volatile so the store survives; this buffer is dead afterwards, which is exactly what gets elided. */
    volatile std::uint8_t *const sink = key.bytes;
    for (std::size_t i = 0U; i < kKeyBytes; ++i) {
        sink[i] = 0U;
    }
    key.valid = 0U;
    key.fingerprint = 0U;
}
}  // namespace

bool LoadKeyFromEnvironment(Key &key)
{
    Wipe(key);

    const char *const raw = std::getenv(kKeyEnvName);
    if (raw == nullptr) {
        RT_LOG(RT_LOG_ERROR, "Secure DMA needs %s set to 64 hexadecimal characters; the secure path will "
               "not be armed and H2D/D2H copies will be refused rather than sent in the clear.",
               kKeyEnvName);
        LogKey(0U, "host", 0U, false, "ASCEND_SECURE_MEMCPY_KEY (absent)");
        return false;
    }

    std::size_t length = 0U;
    while ((length <= kHexCharacters) && (raw[length] != '\0')) {
        ++length;
    }
    if (length != kHexCharacters) {
        /*
         * Length is checked before content so the error names the actual problem. A truncated paste and a
         * stray trailing character produce completely different fixes, and "invalid key" tells you neither.
         */
        RT_LOG(RT_LOG_ERROR, "%s must be exactly %zu hexadecimal characters; it is %s.", kKeyEnvName,
               kHexCharacters, (length > kHexCharacters) ? "longer" : "shorter");
        LogKey(0U, "host", 0U, false, "ASCEND_SECURE_MEMCPY_KEY (wrong length)");
        return false;
    }

    for (std::size_t i = 0U; i < kKeyBytes; ++i) {
        const int high = HexValue(raw[i * 2U]);
        const int low = HexValue(raw[(i * 2U) + 1U]);
        if ((high < 0) || (low < 0)) {
            Wipe(key);
            RT_LOG(RT_LOG_ERROR, "%s contains a character that is not hexadecimal at position %zu.",
                   kKeyEnvName, (high < 0) ? (i * 2U) : ((i * 2U) + 1U));
            LogKey(0U, "host", 0U, false, "ASCEND_SECURE_MEMCPY_KEY (not hexadecimal)");
            return false;
        }
        key.bytes[i] = static_cast<std::uint8_t>((high << 4) | low);
    }

    key.valid = 1U;
    key.fingerprint = KeyFingerprint(key.bytes, kKeyBytes);
    LogKey(0U, "host", key.fingerprint, true, kKeyEnvName);
    return true;
}
}  // namespace secure_dma
