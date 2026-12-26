#include "frame_sink.hpp"
#include <algorithm>
#include <cstring>
#include <limits>

namespace outrun::vita {
namespace {
bool fits(std::size_t bytes, std::size_t pitch, std::uint32_t w, std::uint32_t h) {
    if (!w || !h || w > std::numeric_limits<std::size_t>::max() / 4u) return false;
    const std::size_t row = std::size_t(w) * 4u;
    return pitch >= row && row <= bytes && std::size_t(h - 1u) <= (bytes - row) / pitch;
}
}
bool valid_frame(const RgbaFrame& f) {
    return f.data && fits(f.bytes, f.pitch, f.width, f.height);
}
bool scale_letterbox(const RgbaFrame& src, std::uint8_t* dst, std::size_t bytes,
                     std::size_t pitch, std::uint32_t width, std::uint32_t height) {
    if (!valid_frame(src) || !dst || !fits(bytes, pitch, width, height)) return false;
    // Caller owns disjoint source/destination buffers; padding is left untouched.
    for (std::uint32_t y = 0; y < height; ++y) {
        auto* row = dst + std::size_t(y) * pitch;
        for (std::uint32_t x = 0; x < width; ++x) {
            const auto offset = std::size_t(x) * 4u;
            row[offset] = row[offset+1u] = row[offset+2u] = 0;
            row[offset+3u] = 255;
        }
    }
    std::uint32_t w = width, h = height;
    if (std::uint64_t(width) * src.height > std::uint64_t(height) * src.width)
        w = std::max(1u, std::uint32_t(std::uint64_t(height) * src.width / src.height));
    else
        h = std::max(1u, std::uint32_t(std::uint64_t(width) * src.height / src.width));
    const auto ox = (width - w) / 2u, oy = (height - h) / 2u;
    for (std::uint32_t y = 0; y < h; ++y) {
        const auto sy = std::uint32_t(std::uint64_t(y) * src.height / h);
        auto* out = dst + std::size_t(oy + y) * pitch + std::size_t(ox) * 4u;
        const auto* in = src.data + std::size_t(sy) * src.pitch;
        for (std::uint32_t x = 0; x < w; ++x) {
            const auto sx = std::uint32_t(std::uint64_t(x) * src.width / w);
            std::memcpy(out + std::size_t(x) * 4u, in + std::size_t(sx) * 4u, 4u);
        }
    }
    return true;
}
}
