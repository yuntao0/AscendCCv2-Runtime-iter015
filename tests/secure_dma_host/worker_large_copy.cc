#include "worker_crypto_gate.hpp"
#define FrameSeal GatedFrameSeal
#define FrameUnseal GatedFrameUnseal
#include "../../src/runtime/core/src/memory/secure_dma/secure_dma_large_copy.cc"
#undef FrameSeal
#undef FrameUnseal
