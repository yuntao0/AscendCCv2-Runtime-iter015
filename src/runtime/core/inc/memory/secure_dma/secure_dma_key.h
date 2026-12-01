/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#ifndef CCE_RUNTIME_SECURE_DMA_KEY_H
#define CCE_RUNTIME_SECURE_DMA_KEY_H

#include <cstdint>

#include "memory/secure_dma/secure_dma_crypto.h"

/*
 * Where the host's key comes from.
 *
 * DESIGN REFERENCE: 810 3.6 puts key provisioning out of scope for this phase, so this reads one
 * environment variable and nothing else. That is a deliberate placeholder, and it is the only thing in the
 * design that is: everything else here is meant to survive contact with a real key source, which is why the
 * key reaches the rest of the code as an opaque `Key` rather than as "the value of a variable".
 *
 * REFUSAL, NEVER DOWNGRADE. Every failure below leaves the key invalid, and an invalid key makes the
 * Context refuse to arm -- so H2D and D2H fail rather than going out in the clear (810 3.7). A path that
 * "continued without encryption because the key was missing" would be the one failure the whole feature
 * exists to prevent, and it would be invisible.
 */
namespace secure_dma {
/* The variable, named here so the tests and the bring-up guide agree with the code. */
constexpr const char *kKeyEnvName = "ASCEND_SECURE_MEMCPY_KEY";

/*
 * Load 32 bytes from 64 hexadecimal characters.
 *
 * Exactly 64: not "at least", not "up to". A short value is a truncated paste and a long one is a stray
 * character, and either silently accepted would give two machines different keys that both looked fine.
 *
 * Returns false and logs on: absent, wrong length, any non-hex character. `key` is zeroed on every failure
 * path so a partially parsed value cannot be mistaken for a usable one.
 */
bool LoadKeyFromEnvironment(Key &key);
}  // namespace secure_dma

#endif  // CCE_RUNTIME_SECURE_DMA_KEY_H
