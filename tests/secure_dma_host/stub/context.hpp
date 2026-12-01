#pragma once
#include "memory/secure_dma/secure_dma_engine.h"
#include "stream.hpp"
namespace cce { namespace runtime {
class Context {
public:
    Context(Device& device, Stream& stream, std::shared_ptr<secure_dma::Engine> value)
        : device_(&device), default_(&stream), engine(std::move(value)) { stream.context = this; }
    Device* Device_() const { return device_; }
    Stream* DefaultStream_() const { return default_; }
    Stream* OnlineStream_() const { return default_; }
    rtError_t AcquireSecureDmaEngine(std::shared_ptr<secure_dma::Engine>& out) {
        out = engine; return armingError;
    }
    Device* device_;
    Stream* default_;
    std::shared_ptr<secure_dma::Engine> engine;
    rtError_t armingError = RT_ERROR_NONE;
};
}}
