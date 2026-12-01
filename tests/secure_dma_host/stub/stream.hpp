#pragma once
#include <functional>
#include "memory/secure_dma/secure_dma_completion.h"
#include <vector>
#include <cstddef>
namespace cce {
namespace runtime {
class Device;
class Context;
class Model { public: virtual ~Model() = default; };
class Stream {
public:
    explicit Stream(Device* device = nullptr) : device_(device) {}
    Device* Device_() const { return device_; }
    int Id_() const { return id; }
    int AllocTaskStreamId() const { return captureOwner ? captureOwner->Id_() : Id_(); }
    Context* Context_() const { return context; }
    std::uint32_t Flags() const { return flags; }
    int id = 1;
    std::uint32_t flags = 0;
    Context* context = nullptr;
    template<class T> void InsertPendingList(std::uint32_t, T*) {}
    Stream* GetCaptureStream() const { return captureOwner; }
    Model* Model_() const { return model; }
    Stream* captureOwner = nullptr;
    Model* model = nullptr;
    std::vector<std::function<void()>> tasks;
    bool IsCapturing() const { return capturing; }
    bool capturing = false;
    rtError_t Synchronize(bool = false, int32_t timeout = -1) { Run(); return secure_dma::HostCompletion::WaitStream(this, timeout); }
    void Run()
    {
        for (auto& task : tasks) {
            task();
        }
        tasks.clear();
    }
    void Replay()
    {
        for (auto& task : tasks) {
            task();
        }
    }
private:
    Device* device_;
};
} // namespace runtime
} // namespace cce
