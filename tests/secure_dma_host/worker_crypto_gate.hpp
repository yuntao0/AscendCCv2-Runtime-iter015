#pragma once
#include "memory/secure_dma/secure_dma_large_frame.h"

// Only the large-copy translation unit uses these boundaries. The scheduling gates delegate
// to the production frame and crypto implementation after deterministic worker coordination.
namespace secure_dma {
std::int32_t GatedFrameSeal(const Key&, NonceSource&, const void*, std::size_t, void*, std::size_t,
    std::uint64_t, std::uint64_t, Direction);
std::int32_t GatedFrameUnseal(const Key&, const void*, std::size_t, void*, std::size_t,
    std::uint64_t, std::uint64_t, Direction);
} // namespace secure_dma
