#pragma once
#include "scene_device.hpp"

namespace outrun::vita {
// The command device can derive directly from PcD3D9StateDevice.
// Implementations must never fall back to CPU pixels.
class HardwareScene : public SceneOutput {
public:
    virtual ~HardwareScene() = default;
    virtual void begin_gpu_frame() = 0;
    virtual bool blit_gpu_frame(std::string& error) = 0;
    virtual bool blit_gpu_rgba(const RgbaFrame&, std::string& error) = 0;
    virtual void finish_gpu_scene() = 0;
};
}
