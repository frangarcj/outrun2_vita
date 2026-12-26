#include "input.hpp"
#include <psp2/ctrl.h>

namespace outrun::vita {
static_assert(std::uint32_t(Select)==SCE_CTRL_SELECT && std::uint32_t(Start)==SCE_CTRL_START);
static_assert(std::uint32_t(Up)==SCE_CTRL_UP && std::uint32_t(Right)==SCE_CTRL_RIGHT &&
              std::uint32_t(Down)==SCE_CTRL_DOWN && std::uint32_t(Left)==SCE_CTRL_LEFT);
static_assert(std::uint32_t(L)==SCE_CTRL_LTRIGGER && std::uint32_t(R)==SCE_CTRL_RTRIGGER);
static_assert(std::uint32_t(Cross)==SCE_CTRL_CROSS && std::uint32_t(Circle)==SCE_CTRL_CIRCLE &&
              std::uint32_t(Square)==SCE_CTRL_SQUARE && std::uint32_t(Triangle)==SCE_CTRL_TRIANGLE);
int initialize_controller() noexcept {
    return sceCtrlSetSamplingMode(SCE_CTRL_MODE_ANALOG);
}
int read_controller(PadMapper& mapper, runtime::PadSnapshot& snapshot) noexcept {
    SceCtrlData pad{};
    const int result=sceCtrlPeekBufferPositive(0,&pad,1);
    if (result>0) {
        snapshot=mapper.update({true,pad.buttons,pad.lx,pad.ly,pad.rx,pad.ry});
    } else if (result==0) {
        snapshot=mapper.unchanged();
    } else {
        // A failed read must not leave throttle or buttons stuck on.
        snapshot=mapper.update({});
    }
    return result;
}
}
