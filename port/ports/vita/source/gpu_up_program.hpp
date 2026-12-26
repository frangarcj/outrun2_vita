#pragma once
#include "gpu_vertex_program.hpp"
#include "platform/pc_d3d9.hpp"
#include <vector>
namespace outrun::vita {
struct GpuUpLayout {
    bool rhw{};
    unsigned bytes{};
    std::vector<platform::PcVertexElement> fields;
};
GpuUpLayout gpu_up_layout(unsigned fvf,unsigned stride);
GpuVertexProgram gpu_up_fixed_program(unsigned fvf);
}
