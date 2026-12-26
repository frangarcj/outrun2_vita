#pragma once
#include "platform/pc_shader_programs.hpp"
#include <string>
#include <vector>
namespace outrun::vita {
enum class VertexAlphaKind : unsigned { Unknown, ConstOne, ConstC18, V5MulC18, C18MulC10, V5Direct, LitC18C19, LitV5, LitC18C19NoC16 };
struct GpuVertexProgram {
    std::string source;
    std::vector<unsigned> constants; // Packed GPU uniform -> original D3D register.
    std::uint64_t const_mask[4]{};   // 256-bit mask of D3D VS constant registers read.
    unsigned inputs{};
    VertexAlphaKind alpha_kind{VertexAlphaKind::Unknown};
};
GpuVertexProgram gpu_vertex_program(const platform::PcShaderProgram&,unsigned bgra_inputs);
}
