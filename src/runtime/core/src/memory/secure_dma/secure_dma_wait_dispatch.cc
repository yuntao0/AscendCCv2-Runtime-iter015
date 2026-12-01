// Copyright (c) 2026 Huawei Technologies Co., Ltd.
#include "memory/secure_dma/secure_dma_runtime.h"
#include "api.hpp"
#include "device.hpp"
#include "drv/driver.hpp"
#include "runtime.hpp"
#include "stream.hpp"
namespace secure_dma {
bool Dispatch::SupportsSecureCopy(cce::runtime::Stream* stream) const
{
    // All secure paths use David value-wait tasks in online-host mode.
    return stream != nullptr && stream->Device_() != nullptr && stream->Device_()->IsDavidPlatform() &&
           stream->Device_()->Driver_() != nullptr &&
           stream->Device_()->Driver_()->GetRunMode() == RT_RUN_MODE_ONLINE &&
           !cce::runtime::Runtime::Instance()->isRK3588HostCpu();
}

std::int32_t Dispatch::SubmitValueWait(cce::runtime::Stream* stream, std::uint64_t address, std::uint64_t value)
{
    if (!SupportsSecureCopy(stream) || address == 0 || (address & 7U) != 0) {
        return kStatusBadArgs;
    }
    // MEM_WAIT_VALUE_TYPE_EQ = 1; Api dispatches to David CondMemWaitValue, including software-SQ capture.
    return api_.MemWaitValue(reinterpret_cast<const void*>(address), value, 1U, stream) == RT_ERROR_NONE ?
               kStatusOk :
               kStatusInternal;
}
} // namespace secure_dma
