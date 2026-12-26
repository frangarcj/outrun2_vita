#pragma once
#include "frame_sink.hpp"
#include "platform/pc_d3d9_state.hpp"
#include <functional>
#include <memory>
#include <stdexcept>

namespace outrun::vita {
// Presentation/status is independent of the D3D command implementation.
// Hardware devices have no CPU framebuffer and retain their own error channel.
class SceneOutput {
public:
    virtual ~SceneOutput() = default;
    virtual std::string scene_error() const = 0;
    virtual std::uint32_t presentation_target() const = 0;
    virtual RgbaFrame cpu_frame() const { return {}; }
};
inline SceneOutput& scene_output(platform::PcD3D9StateDevice& device) {
    auto* output=dynamic_cast<SceneOutput*>(&device);
    if(!output)throw std::runtime_error("Scene device lacks presentation/status interface");
    return *output;
}
using SceneDeviceFactory=std::function<std::unique_ptr<platform::PcD3D9StateDevice>(std::uint32_t,std::uint32_t)>;
std::unique_ptr<platform::PcD3D9StateDevice> make_reference_scene_device(std::uint32_t,std::uint32_t);
}
