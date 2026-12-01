// Copyright (c) 2026 Huawei Technologies Co., Ltd.
// Licensed under CANN Open Software License Agreement Version 2.0; see LICENSE.
#ifndef CCE_RUNTIME_SECURE_DMA_AES_CTR_H
#define CCE_RUNTIME_SECURE_DMA_AES_CTR_H
#include <cstddef>
#include <cstdint>
namespace cce { namespace runtime {
// AES-256-CTR: counter = nonce[12] || BE32(blockIndex), blockIndex starts at zero.
// In-place operation and partial final blocks are supported. No authentication.
// Reject invalid pointers and counter exhaustion before writing. Zero length is a no-op.
bool Aes256CtrCrypt(const uint8_t key[32], const uint8_t nonce[12],
                    const uint8_t *input, size_t length, uint8_t *output);
inline bool Aes256CtrLengthValid(size_t length)
{
    return (static_cast<uint64_t>(length) / 16U + (length % 16U != 0U ? 1U : 0U)) <= (UINT64_C(1) << 32U);
}
} }
#endif
