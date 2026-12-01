#pragma once
#include "runtime/base.h"
#include "stream.hpp"
#include "memory/secure_dma/secure_dma_capture_resource.h"
#include <memory>
#include <vector>
namespace cce {
namespace runtime {
class CaptureModel : public Model {
public:
    std::uint32_t Id_() const { return id; }
    std::uint32_t id = 0;
    bool softwareSq = true;
    bool terminated = false;
    void TerminateCapture() { terminated = true; }
    bool executionStopped = true;
    bool IsSoftwareSqEnable() const { return softwareSq; }
    ~CaptureModel()
    {
        for (const auto& resource : resources) {
            resource->ReleaseCapture(executionStopped);
        }
    }
    std::vector<std::shared_ptr<secure_dma::CaptureResource>> resources;
    rtError_t AddSecureDmaResource(std::shared_ptr<secure_dma::CaptureResource> resource)
    {
        resources.push_back(std::move(resource));
        return RT_ERROR_NONE;
    }
};
} // namespace runtime
} // namespace cce
