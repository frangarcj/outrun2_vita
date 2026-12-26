#pragma once
#include "hardware_scene.hpp"
#include "platform/pc_soft_d3d9.hpp"
#include <memory>

namespace outrun::vita {
// Owns a GXM-backed rasterizer. Vertex decoding/recovered VS remain on CPU;
// triangle coverage, texture sampling, pixel programs, blending/depth use GPU.
std::unique_ptr<platform::PcSoftD3D9Device> make_vitagl_device(std::uint32_t width,std::uint32_t height);
bool finish_vitagl_session(std::string& error);
// vglSwapBuffers with GL error checks, on the thread that owns vitaGL.
bool swap_vitagl_buffers(std::string& error);
class VitaGpuFrameSink final : public FrameSink {
public:
    bool present(const RgbaFrame&,std::string& error) override;
    bool present_accelerated(std::string& error) override;
};
}
