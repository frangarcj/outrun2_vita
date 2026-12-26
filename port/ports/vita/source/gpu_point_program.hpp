#pragma once
#include "gpu_vertex_program.hpp"
#include <array>
#include <cstdint>
#include <vector>
namespace outrun::vita {
struct GpuPointConfig {std::array<float,4> size,scale;};
struct GpuPointInput {float xyz[3];std::uint32_t colour;float corner[2];};
GpuPointConfig gpu_point_config(const std::array<std::uint32_t,256>&);
// Duplicate raw attributes and attach static corners only. Projection and size
// calculation run in the GPU vertex program, never in this input preparation.
std::vector<GpuPointInput> gpu_point_inputs(unsigned,const void*,unsigned);
GpuVertexProgram gpu_point_program();
}
