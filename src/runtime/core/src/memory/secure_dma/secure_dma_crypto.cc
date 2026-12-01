/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#include "memory/secure_dma/secure_dma_crypto.h"

#include "memory/secure_dma/secure_dma_aes_ctr.h"

#include <fcntl.h>
#include <unistd.h>

namespace secure_dma {
namespace {
using cce::runtime::Aes256CtrCrypt;

void CopyBytes(std::uint8_t *const dest, const std::uint8_t *const source, const std::size_t length)
{
    for (std::size_t i = 0U; i < length; ++i) {
        dest[i] = source[i];
    }
}

}  // namespace

std::uint32_t KeyFingerprint(const std::uint8_t *const keyBytes, const std::size_t length)
{
    if ((keyBytes == nullptr) || (length == 0U)) {
        return 0U;
    }
    std::uint64_t hash = 1469598103934665603ULL;
    for (std::size_t i = 0U; i < length; ++i) {
        hash ^= static_cast<std::uint64_t>(keyBytes[i]);
        hash *= 1099511628211ULL;
    }
    return static_cast<std::uint32_t>((hash >> 32U) ^ (hash & 0xFFFFFFFFULL));
}

bool HostNonceSource::Next(std::uint8_t *const out)
{
    int fd = ::open("/dev/urandom", O_RDONLY);
    if (fd < 0) {
        return false;
    }
    std::size_t filled = 0U;
    while (filled < kNonceBytes) {
        const ssize_t got = ::read(fd, out + filled, kNonceBytes - filled);
        if (got <= 0) {
            (void)::close(fd);
            return false;
        }
        filled += static_cast<std::size_t>(got);
    }
    (void)::close(fd);
    return true;
}

std::int32_t SecureSeal(const Key &key, NonceSource &nonces, const void *const plain,
                        const std::size_t plainLength, void *const slot, const std::size_t slotCapacity, std::size_t *const slotUsed)
{
    if ((plain == nullptr) || (slot == nullptr) || (slotUsed == nullptr) || (plainLength == 0U) || (plainLength > UINT32_MAX)) {
        return kStatusBadArgs;
    }
    if (key.valid == 0U) {
        return kStatusNoKey;
    }
    const std::size_t needed = SecureSlotSize(plainLength);
    if (slotCapacity < needed) {
        return kStatusBadArgs;
    }

    auto *const header = static_cast<SlotHeader *>(slot);
    std::uint8_t nonce[kNonceBytes] = {0U};
    if (!nonces.Next(nonce)) {
        return kStatusNoKey;
    }

    auto *const cipher = static_cast<std::uint8_t *>(slot) + kSlotHeaderSize;
    const bool ok = Aes256CtrCrypt(key.bytes, nonce, static_cast<const std::uint8_t *>(plain), plainLength, cipher);
    if (!ok) {
        return kStatusCryptoFailed;
    }

    header->cipherLength = static_cast<std::uint32_t>(plainLength);
    CopyBytes(header->nonce, nonce, kNonceBytes);
    for (auto &word : header->reserved) { word = 0U; }
    header->magic = kSlotMagic;

    *slotUsed = needed;
    return kStatusOk;
}

std::int32_t SecureUnseal(const Key &key, const void *const slot, const std::size_t slotUsed,
                          void *const plain,
                          const std::size_t plainLength)
{
    if ((slot == nullptr) || (plain == nullptr) || (plainLength == 0U) || (plainLength > UINT32_MAX)) {
        return kStatusBadArgs;
    }
    if (key.valid == 0U) {
        return kStatusNoKey;
    }
    if (slotUsed < kSlotHeaderSize) {
        return kStatusBadSlot;
    }

    const auto *const header = static_cast<const SlotHeader *>(slot);
    if (header->magic != kSlotMagic) {
        return kStatusBadSlot;
    }
    if (static_cast<std::size_t>(header->cipherLength) != plainLength) {
        return kStatusBadSlot;
    }
    if (slotUsed < SecureSlotSize(plainLength)) {
        return kStatusBadSlot;
    }

    for (const auto word : header->reserved) { if (word != 0U) { return kStatusBadSlot; } }
    const auto *const cipher = static_cast<const std::uint8_t *>(slot) + kSlotHeaderSize;
    const bool ok = Aes256CtrCrypt(key.bytes, header->nonce, cipher, plainLength, static_cast<std::uint8_t *>(plain));
    if (!ok) {
        return kStatusCryptoFailed;
    }
    return kStatusOk;
}
}  // namespace secure_dma
