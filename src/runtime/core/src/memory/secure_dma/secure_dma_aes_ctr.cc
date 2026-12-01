// Copyright (c) 2026 Huawei Technologies Co., Ltd.
// Licensed under CANN Open Software License Agreement Version 2.0; see LICENSE.
// Runtime uses the Host OpenSSL backend; the device cipher belongs to AICPU.
#include "memory/secure_dma/secure_dma_aes_ctr.h"
#ifdef SECURE_MEMCPY_NO_CRYPTO
#error "SECURE_MEMCPY_NO_CRYPTO is unsupported: secure copies require AES-256-CTR"
#endif
#include <openssl/evp.h>
#include <climits>
namespace cce { namespace runtime {
bool Aes256CtrCrypt(const uint8_t key[32], const uint8_t nonce[12],
                    const uint8_t *input, size_t length, uint8_t *output)
{
    if (key == nullptr || nonce == nullptr || !Aes256CtrLengthValid(length) ||
        (length != 0U && (input == nullptr || output == nullptr))) { return false; }
    if (length == 0U) { return true; }
    uint8_t counter[16] = {};
    for (size_t i = 0U; i < 12U; ++i) { counter[i] = nonce[i]; }
    EVP_CIPHER_CTX *ctx = EVP_CIPHER_CTX_new();
    if (ctx == nullptr) { return false; }
    bool ok = EVP_EncryptInit_ex(ctx, EVP_aes_256_ctr(), nullptr, key, counter) == 1;
    size_t pos = 0U;
    while (ok && pos < length) {
        const int count = static_cast<int>((length - pos > static_cast<size_t>(INT_MAX)) ? INT_MAX : length - pos);
        int written = 0;
        ok = EVP_EncryptUpdate(ctx, output + pos, &written, input + pos, count) == 1 && written == count;
        pos += static_cast<size_t>(count);
    }
    uint8_t tail[16];
    int finalBytes = 0;
    if (ok) { ok = EVP_EncryptFinal_ex(ctx, tail, &finalBytes) == 1 && finalBytes == 0; }
    EVP_CIPHER_CTX_free(ctx);
    return ok;
}
} }
