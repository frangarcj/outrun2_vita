#pragma once
#include <cstddef>
#include <cstdint>
#include <string>

namespace outrun::vita {
struct RgbaFrame {
    const std::uint8_t* data{};
    std::size_t bytes{}, pitch{};
    std::uint32_t width{}, height{};
};
bool valid_frame(const RgbaFrame& frame);
// The output is RGBA8 as bytes, including opaque-black letterbox margins.
bool scale_letterbox(const RgbaFrame& source, std::uint8_t* destination,
                     std::size_t bytes, std::size_t pitch,
                     std::uint32_t width, std::uint32_t height);
class FrameSink {
public:
    virtual ~FrameSink() = default;
    virtual bool present(const RgbaFrame&, std::string& error) = 0;
    virtual bool present_accelerated(std::string& error) {
        error = "This frame sink cannot present GPU output";
        return false;
    }
};
}
