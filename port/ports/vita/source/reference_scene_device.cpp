#include "scene_device.hpp"
#include "gpu_point_program.hpp"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <cstdlib>
#include "platform/pc_soft_d3d9.hpp"

namespace outrun::vita {
namespace {
class ReferenceSceneDevice final:public platform::PcSoftD3D9Device,public SceneOutput {
public:
    // OR2_HOST_COUNT_ONLY=1: draws are counted, not rasterised (host profiles of the game thread).
    ReferenceSceneDevice(std::uint32_t w,std::uint32_t h):PcSoftD3D9Device(w,h){count_only=std::getenv("OR2_HOST_COUNT_ONLY")!=nullptr;}
    void draw_primitive_up(unsigned type,unsigned count,const void* data,unsigned stride)override{
        if(type!=1||count_only){PcSoftD3D9Device::draw_primitive_up(type,count,data,stride);return;}
        if(!count)return;
        if(fvf()!=0x42||vertex_shader||!data||stride<16||stride>65535||std::uint64_t(count)*6>65535||std::uint64_t(count)*stride>8u*1024u*1024u)
            throw std::runtime_error("Unsupported reference point sprite layout/bounds");
        const auto cfg=gpu_point_config(render);
        const auto matrix=transform_wvp();
        auto transform=[](const std::array<float,4>& p,const std::array<float,16>& m){
            std::array<float,4> q{};
            for(unsigned i=0;i<4;++i)for(unsigned j=0;j<4;++j)q[i]+=p[j]*m[j*4+i];
            return q;
        };
        struct Point {float x,y,z,w;unsigned colour;float uv[6][2];};
        const auto saved_fvf=fvf(),saved_cull=render[22];set_fvf(0x644);render[22]=1;
        struct Restore {ReferenceSceneDevice& d;unsigned f,c;~Restore(){d.set_fvf(f);d.render[22]=c;}} restore{*this,saved_fvf,saved_cull};
        for(unsigned i=0;i<count;++i){
            const auto* p=static_cast<const unsigned char*>(data)+std::size_t(i)*stride;
            std::array<float,4> xyz{0,0,0,1};unsigned colour;std::memcpy(xyz.data(),p,12);std::memcpy(&colour,p+12,4);
            for(auto v:xyz)if(!std::isfinite(v))throw std::runtime_error("Non-finite reference point position");
            const auto q=transform(xyz,matrix);
            for(auto v:q)if(!std::isfinite(v))throw std::runtime_error("Non-finite reference point projection");
            // D3D9 clips point depth by centre, but permits partial XY sprites.
            if(!(q[3]>0)||q[2]<0||q[2]>q[3])continue;
            float size=cfg.size[0];
            if(cfg.size[3]){const auto eye=transform(transform(xyz,transform_world),transform_view);
                const auto distance=std::sqrt(eye[0]*eye[0]+eye[1]*eye[1]+eye[2]*eye[2]);
                const auto denominator=cfg.scale[0]+cfg.scale[1]*distance+cfg.scale[2]*distance*distance;
                if(!std::isfinite(denominator))throw std::runtime_error("Non-finite reference point attenuation");
                size=denominator>0?soft_viewport_.h*size/std::sqrt(denominator):cfg.size[2];}
            size=std::clamp(size,cfg.size[1],cfg.size[2]);
            const float x=soft_viewport_.x+(q[0]/q[3]+1)*soft_viewport_.w/2,y=soft_viewport_.y+(1-q[1]/q[3])*soft_viewport_.h/2;
            Point v[4]{};
            for(unsigned k=0;k<4;++k){v[k].x=x+((k&1)?size/2:-size/2);v[k].y=y+((k&2)?size/2:-size/2);v[k].z=q[2]/q[3];v[k].w=1/q[3];v[k].colour=colour;
                for(auto& uv:v[k].uv){uv[0]=cfg.scale[3]?float(k&1):0;uv[1]=cfg.scale[3]?float((k>>1)&1):0;}}
            PcSoftD3D9Device::draw_primitive_up(5,2,v,sizeof(Point));
        }
    }
    std::string scene_error()const override{return errors.empty()?std::string{}:errors.front();}
    std::uint32_t presentation_target()const override{return BackBuffer;}
    RgbaFrame cpu_frame()const override{
        return {rgba().data(),rgba().size(),std::size_t(width())*4u,width(),height()};
    }
};
}
std::unique_ptr<platform::PcD3D9StateDevice> make_reference_scene_device(std::uint32_t w,std::uint32_t h){
    return std::make_unique<ReferenceSceneDevice>(w,h);
}
}
