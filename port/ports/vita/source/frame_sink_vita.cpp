#include "frame_sink_vita.hpp"
#include <psp2/display.h>
#include <psp2/kernel/sysmem.h>

namespace outrun::vita {
namespace {
constexpr std::size_t SlotBytes = 0x200000u;
constexpr std::uint32_t Width = 960, Height = 544;
bool failure(std::string& error, const char* action, int code) {
    error = std::string(action) + ": " + std::to_string(code);
    return false;
}
}
VitaFrameSink::~VitaFrameSink() {
    // Once submitted, keep backing memory alive until sceKernelExitProcess.
    // This sink is process-lifetime; do not free memory still used for scanout.
    if (block_ >= 0 && !scanned_out_) sceKernelFreeMemBlock(block_);
}
bool VitaFrameSink::present(const RgbaFrame& frame, std::string& error) {
    if (!valid_frame(frame)) { error = "Invalid RGBA frame"; return false; }
    if (!pixels_) {
        block_ = sceKernelAllocMemBlock("or2-scene-buffers", SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW,
                                       2u * SlotBytes, nullptr);
        if (block_ < 0) return failure(error, "Display allocation", block_);
        void* base = nullptr;
        const int rc = sceKernelGetMemBlockBase(block_, &base);
        if (rc < 0) {
            sceKernelFreeMemBlock(block_); block_ = -1;
            return failure(error, "Display buffer address", rc);
        }
        pixels_ = static_cast<std::uint8_t*>(base);
    }
    auto* back = pixels_ + back_ * SlotBytes;
    if (!scale_letterbox(frame, back, SlotBytes, Width * 4u, Width, Height)) {
        error = "Display frame scaling failed"; return false;
    }
    SceDisplayFrameBuf descriptor{};
    descriptor.size = sizeof(descriptor); descriptor.base = back;
    descriptor.pitch = Width; descriptor.width = Width; descriptor.height = Height;
    descriptor.pixelformat = SCE_DISPLAY_PIXELFORMAT_A8B8G8R8;
    int rc = sceDisplaySetFrameBuf(&descriptor, SCE_DISPLAY_SETBUF_NEXTFRAME);
    if (rc < 0) return failure(error, "Display submit", rc);
    scanned_out_ = true;
    // Do not reuse the former front buffer until the requested switch occurred.
    rc = sceDisplayWaitSetFrameBuf();
    if (rc < 0) return failure(error, "Display switch wait", rc);
    back_ ^= 1u;
    return true;
}
}
