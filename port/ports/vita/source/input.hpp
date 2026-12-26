#pragma once
#include "runtime/host_platform.hpp"
#include <cstdint>

namespace outrun::vita {
// Hardware bits are checked against VitaSDK in input_vita.cpp.
enum Button : std::uint32_t {
    Select=0x0001, Start=0x0008, Up=0x0010, Right=0x0020,
    Down=0x0040, Left=0x0080, L=0x0100, R=0x0200,
    Triangle=0x1000, Circle=0x2000, Cross=0x4000, Square=0x8000
};
struct Sample {
    bool connected{};
    std::uint32_t buttons{};
    std::uint8_t lx{128}, ly{128}, rx{128}, ry{128};
};
// Hardware deadzone around center (128) to filter PS Vita analog stick drift,
// rescaled smoothly over the remaining travel so full deflection still reaches
// exact [-32768, 32767].
inline constexpr std::int32_t AnalogDeadzone=16;
std::int32_t axis(std::uint8_t value, bool invert=false) noexcept;
class PadMapper {
public:
    runtime::PadSnapshot update(const Sample& sample) noexcept;
    runtime::PadSnapshot unchanged() const noexcept;
private:
    runtime::PadSnapshot previous_{};
};
// Vita implementation: >0 new sample, 0 no new sample, <0 hardware error.
int initialize_controller() noexcept;
int read_controller(PadMapper& mapper, runtime::PadSnapshot& snapshot) noexcept;
}
