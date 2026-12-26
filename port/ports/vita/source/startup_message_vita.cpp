#include "startup_message.hpp"
#include <psp2/appmgr.h>
#include <psp2/ctrl.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>
#include <cstdio>
extern "C" {
#include "debugScreen.h"
}
namespace outrun::vita {
namespace {
constexpr char Pending[]="ux0:data/outrun2-vita/state/error.txt";
bool exists(const char* path){SceIoStat s;return sceIoGetstat(path,&s)>=0;}
}
void show_message(const std::string& text){
    if(psvDebugScreenInit()<0)return;
    if(auto* font=psvDebugScreenScaleFont2x(psvDebugScreenGetFont()))psvDebugScreenSetFont(font); // 60 columns
    psvDebugScreenPuts("\n  OutRun 2006 for PS Vita (unofficial port, beta)\n\n");
    psvDebugScreenPuts(text.c_str());
    psvDebugScreenPuts("\n\n  Press X to close.\n");
    sceKernelDelayThread(500000);   // the button that opened the app
    SceCtrlData pad{};
    do{sceKernelDelayThread(20000);sceCtrlPeekBufferPositive(0,&pad,1);}while(!(pad.buttons&SCE_CTRL_CROSS));
}
std::string missing_requirement(){
    if(!exists("ux0:data/outrun2-vita/game/OR2006C2C.EXE"))
        return "  The game data is missing.\n\n"
               "  Build it from your own Steam copy of the game at\n"
               "  https://frangarcj.github.io/outrun2_vita/\n\n"
               "  Then extract the ZIP into the root of ux0:\n\n"
               "  This file has to exist:\n"
               "  ux0:data/outrun2-vita/game/OR2006C2C.EXE\n";
    if(!exists("ur0:data/libshacccg.suprx")&&!exists("ur0:data/external/libshacccg.suprx"))
        return "  libshacccg.suprx is missing.\n\n"
               "  Extract it from your console. To find a guide, search\n"
               "  the web for: extract libshacccg.suprx\n\n"
               "  This file has to exist:\n  ur0:data/libshacccg.suprx\n";
    return {};
}
std::string take_pending_error(){
    std::string text;
    if(auto* in=std::fopen(Pending,"r")){
        char part[256];while(const auto n=std::fread(part,1,sizeof part,in))text.append(part,n);
        std::fclose(in);std::remove(Pending);
    }
    return text;
}
void restart_with_error(const std::string& text){
    auto* out=std::fopen(Pending,"w");
    if(!out)return;
    std::fwrite(text.data(),1,text.size(),out);std::fclose(out);
    sceAppMgrLoadExec("app0:eboot.bin",nullptr,nullptr);
}
}
