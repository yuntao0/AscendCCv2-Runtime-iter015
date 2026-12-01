#pragma once
#include "device.hpp"
#include "runtime.hpp"
#include "memory/secure_dma/secure_dma_runtime.h"
#include <functional>
#include <vector>
namespace cce {
namespace runtime {
#include "copy_slice_size.generated.inc"
class Stream;
class Api {
public:
    Api(Device& dev, const secure_dma::Key& k) : device(dev), key(k) {}
    Device& device;
    secure_dma::Key key;
    bool failOperator = false, failValueWait = false;
    unsigned failOperatorAfter = ~0U;
    std::function<void()> beforeValueWait;
    unsigned waitSubmissions = 0;
    int waitTaskStream = -1, operatorTaskStream = -1;
    std::uint32_t nextTaskId = 0;
    rtError_t MemWaitValue(const void*, std::uint64_t, std::uint32_t, Stream*);
    std::vector<std::uint64_t> anchors;
    std::vector<std::uint32_t> executedProtocols;
    std::vector<secure_dma::OperatorKind> executedOperators;
    void Execute(std::uint64_t anchor, secure_dma::OperatorKind kind);
};
} // namespace runtime
} // namespace cce
