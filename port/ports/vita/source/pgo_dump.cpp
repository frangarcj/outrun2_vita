// Profile-generating builds (-fprofile-arcs -fprofile-info-section=gcov_info):
// VitaSDK's libgcov has no file I/O, so the counters of every instrumented
// unit are serialized with GCC's freestanding __gcov_info_to_gcda into
// ux0:data/outrun2-vita/pgo/, one file per unit named after its .gcda path
// with '/' as '#'. build-perf restores the paths for -fprofile-use.
extern "C" {
#include <gcov.h> // a C header without its own extern "C"
}
#include <psp2/io/stat.h>
#include <cstdio>
#include <cstdlib>
#include <string>

extern "C" {
extern const struct gcov_info* const __start_gcov_info[];
extern const struct gcov_info* const __stop_gcov_info[];
}

namespace outrun::vita {
namespace {
std::FILE* out=nullptr;
unsigned written=0,failed=0;
void open_unit(const char* filename,void*){
    std::string name(filename);
    for(auto& c:name)if(c=='/')c='#';
    out=std::fopen(("ux0:data/outrun2-vita/pgo/"+name).c_str(),"wb");
    if(out)++written;else ++failed;
}
void write_bytes(const void* data,unsigned size,void*){if(out)std::fwrite(data,1,size,out);}
void* allocate(unsigned size,void*){return std::malloc(size);}
}
// Returns the number of units written; failed opens are counted in *failures.
unsigned write_pgo_counters(unsigned* failures){
    sceIoMkdir("ux0:data/outrun2-vita/pgo",0777);
    written=failed=0;
    for(auto* info=__start_gcov_info;info<__stop_gcov_info;++info){
        __gcov_info_to_gcda(*info,open_unit,write_bytes,allocate,nullptr);
        if(out){std::fclose(out);out=nullptr;}
    }
    if(failures)*failures=failed;
    return written;
}
}
