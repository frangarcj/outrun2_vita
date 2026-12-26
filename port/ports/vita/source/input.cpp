#include "input.hpp"

namespace outrun::vita {
std::int32_t axis(std::uint8_t value, bool invert) noexcept {
    const std::int32_t delta=std::int32_t(value)-128;
    if (delta>=-AnalogDeadzone && delta<=AnalogDeadzone) return 0;
    if (delta<0) {
        const std::int32_t mag=-(delta+AnalogDeadzone);
        constexpr std::int32_t span=128-AnalogDeadzone;
        return !invert ? -mag*32768/span : mag*32767/span;
    }
    const std::int32_t mag=delta-AnalogDeadzone;
    constexpr std::int32_t span=127-AnalogDeadzone;
    return !invert ? mag*32767/span : -mag*32768/span;
}
runtime::PadSnapshot PadMapper::update(const Sample& sample) noexcept {
    using namespace runtime;
    PadSnapshot out{};
    out.connected=sample.connected;
    if (sample.connected) {
        static constexpr struct { std::uint32_t hardware; std::uint64_t game; } mapping[]{
            {Cross,PadA},{Circle,PadB},{Square,PadX},{Triangle,PadY},
            {L,PadL},{R,PadR},{Start,PadPlus},{Select,PadMinus},
            {Left,PadLeft},{Up,PadUp},{Right,PadRight},{Down,PadDown}
        };
        for (const auto& button:mapping)
            if (sample.buttons&button.hardware) out.held|=button.game;
        out.left={axis(sample.lx),axis(sample.ly,true)};
        out.right={axis(sample.rx),axis(sample.ry,true)};
    }
    out.down=out.held&~previous_.held;
    out.up=previous_.held&~out.held;
    previous_=out;
    return out;
}
runtime::PadSnapshot PadMapper::unchanged() const noexcept {
    auto out=previous_;
    out.down=0;
    out.up=0;
    return out;
}
}
