#pragma once
#include "frame_sink.hpp"
#include <psp2/types.h>

namespace outrun::vita {
class VitaFrameSink final : public FrameSink {
public:
    VitaFrameSink() = default;
    ~VitaFrameSink() override;
    VitaFrameSink(const VitaFrameSink&) = delete;
    VitaFrameSink& operator=(const VitaFrameSink&) = delete;
    bool present(const RgbaFrame&, std::string& error) override;
private:
    SceUID block_{-1};
    std::uint8_t* pixels_{};
    unsigned back_{};
    bool scanned_out_{};
};
}
