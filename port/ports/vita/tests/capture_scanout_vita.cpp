// Opt-in native diagnostic: dump precisely the CPU memory accepted by the
// display API. This is not a screenshot of Vita3K's rendered window or proof
// of physical scanout. No capture code is linked in a default launcher build.
#include <psp2/display.h>
#include <psp2/kernel/clib.h>
#include <cstdio>
#include <cstdint>

extern "C" int __real_sceDisplaySetFrameBuf(const SceDisplayFrameBuf*, int);
extern "C" int __wrap_sceDisplaySetFrameBuf(const SceDisplayFrameBuf* frame, int sync) {
    const int rc = __real_sceDisplaySetFrameBuf(frame,sync);
    if (rc < 0) return rc;
    static unsigned count = 0;
    ++count;
    if (count != 1 && count % 60 != 0) return rc;
    if (!frame || !frame->base || frame->width != 960 || frame->height != 544 ||
        frame->pitch != 960 || frame->pixelformat != SCE_DISPLAY_PIXELFORMAT_A8B8G8R8) {
        sceClibPrintf("OR2 scanout capture: unsupported framebuffer\n");
        return -1;
    }
    char path[128];
    std::snprintf(path,sizeof path,"ux0:data/outrun2-vita/state/scanout-%06u.ppm",count);
    auto* file = std::fopen(path,"wb");
    if (!file) { sceClibPrintf("OR2 scanout capture: open failed\n"); return -1; }
    bool ok = std::fprintf(file,"P6\n960 544\n255\n") > 0;
    std::uint8_t row[960*3];
    const auto* pixels = static_cast<const std::uint8_t*>(frame->base);
    for (unsigned y=0;y<544 && ok;++y) {
        for (unsigned x=0;x<960;++x)
            for (unsigned c=0;c<3;++c) row[x*3+c]=pixels[(y*960+x)*4+c];
        ok = std::fwrite(row,1,sizeof row,file) == sizeof row;
    }
    if (std::fclose(file) != 0) ok=false;
    sceClibPrintf("OR2 scanout capture: frame=%u success=%d path=%s\n",count,int(ok),path);
    return ok ? rc : -1;
}
