#include "loading_scene.hpp"
#include "platform/pc_dds.hpp"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <stdexcept>
#include <utility>

namespace outrun::vita {
namespace {
bool reject(std::string& error, const std::string& reason) { error=reason; return false; }
}
LoadingScene::LoadingScene(std::uint32_t w, std::uint32_t h, SceneDeviceFactory factory)
    : width_(w),height_(h),factory_(std::move(factory)) {
    if (!w || !h || w>960 || h>544) throw std::invalid_argument("Invalid START surface dimensions");
}
bool LoadingScene::load(platform::FrontendPreviewPack pack, std::string& error) {
    using namespace platform;
    if (pack.scenes.empty())
        return reject(error,"START requires a nonempty preview pack");
    if (pack.scenes.size()>4096 || pack.textures.size()>4096 || pack.draws.size()>65536)
        return reject(error,"START preview exceeds the bring-up resource limits");
    std::map<std::uint32_t,const FrontendPreviewTexture*> sources;
    std::uint64_t decoded_size=0;
    for (const auto& t:pack.textures) {
        if (!t.width || !t.height || t.width>2048 || t.height>2048)
            return reject(error,"START texture dimensions are invalid");
        if (!sources.emplace(t.source_index,&t).second)
            return reject(error,"Duplicate START texture source index");
        std::size_t block=0;
        switch(t.format) {
        case MeshPreviewTextureFormat::bc1: block=8; break;
        case MeshPreviewTextureFormat::bc2: case MeshPreviewTextureFormat::bc3: block=16; break;
        default: return reject(error,"Unsupported START texture format");
        }
        const auto need=std::size_t((t.width+3u)/4u)*((t.height+3u)/4u)*block;
        if (t.bytes.size()<need) return reject(error,"Truncated START texture blocks");
        decoded_size+=std::uint64_t(t.width)*t.height*4u;
        if (decoded_size>32u*1024u*1024u) return reject(error,"START decoded textures exceed 32 MiB");
    }
    for(const auto& s:pack.scenes) {
        if (!s.width || !s.height || s.width>16384 || s.height>16384 ||
            s.first_draw>pack.draws.size() || s.draw_count>pack.draws.size()-s.first_draw)
            return reject(error,"Invalid START scene dimensions or draw range");
        for(std::size_t i=s.first_draw;i<std::size_t(s.first_draw)+s.draw_count;++i) {
            const auto& d=pack.draws[i];
            const auto it=sources.find(d.source_texture);
            if(it==sources.end()) return reject(error,"START draw references a missing texture");
            const auto& t=*it->second;
            if(d.crop[0]>d.crop[2] || d.crop[1]>d.crop[3] || d.crop[2]>t.width || d.crop[3]>t.height)
                return reject(error,"START draw crop is outside its texture");
            for(const auto& corner:d.corners) for(float v:corner)
                if(!std::isfinite(v)||std::fabs(v)>1000000.f) return reject(error,"Invalid START vertex");
        }
    }
    GameUiPack animation;
    if (!pack.animation.empty()) {
        if (!pack.source_texture_count || pack.source_texture_count>4096 ||
            !pack.source_scene_count || pack.source_scene_count>65536 || pack.animation.size()>16u*1024u*1024u)
            return reject(error,"Invalid START animation inventory");
        for (const auto& t:pack.textures) if (t.source_index>=pack.source_texture_count)
            return reject(error,"START animation texture index is outside its inventory");
        if (!make_frontend_animation_view(pack,animation,&error)) return false;
        for (const auto& s:pack.scenes) {
            GameUiScene authored;
            if (!game_ui_scene(animation,s.token&0xffffu,authored) || authored.width!=s.width || authored.height!=s.height)
                return reject(error,"START animation dimensions disagree with its preview");
        }
    }
    // Publish a new pack only after every resource has been checked and uploaded.
    auto device=factory_?factory_(width_,height_):make_reference_scene_device(width_,height_);
    if (!device) return reject(error,"START device creation failed");
    auto& output=scene_output(*device);
    std::map<std::uint32_t,Texture> textures;
    for(auto& t:pack.textures) {
        PcDdsTexture source;
        source.format=t.format==MeshPreviewTextureFormat::bc1?PcDdsTexture::Format::bc1:
                      t.format==MeshPreviewTextureFormat::bc2?PcDdsTexture::Format::bc2:PcDdsTexture::Format::bc3;
        source.width=t.width;source.height=t.height;source.levels=1;
        source.faces={{{t.width,t.height,std::move(t.bytes)}}};
        const auto rgba=pc_dds_rgba(source,0,0);
        if(rgba.size()!=std::size_t(t.width)*t.height*4u) return reject(error,"START texture decoding failed");
        const auto texture=device->create_texture(t.width,t.height,1,0,21,1);
        const auto surface=device->get_surface_level(texture,0);
        std::uint32_t pitch=0;
        auto* out=device->lock_rect(surface,pitch);
        if(!texture || !surface || !out || pitch<t.width*4u)
            return reject(error,"START texture upload failed");
        for(std::uint32_t y=0;y<t.height;++y) for(std::uint32_t x=0;x<t.width;++x) {
            const auto i=(std::size_t(y)*t.width+x)*4u;
            auto* pixel=out+std::size_t(y)*pitch+std::size_t(x)*4u;
            pixel[0]=rgba[i+2];pixel[1]=rgba[i+1];pixel[2]=rgba[i];pixel[3]=rgba[i+3];
        }
        device->unlock_rect(surface);device->release(surface);
        textures.emplace(t.source_index,Texture{texture,t.width,t.height});
    }
    if(const auto why=output.scene_error();!why.empty())return reject(error,why);
    pack.animation.clear();
    pack_=std::move(pack);animation_=std::move(animation);device_=std::move(device);textures_=std::move(textures);
    current_scene_=UINT32_MAX;cursor_=0;
    return true;
}
bool LoadingScene::render(std::uint32_t scene, std::string& error) {
    using namespace platform::d3d9;
    if(!device_ || scene>=pack_.scenes.size()) return reject(error,"START scene is not available");
    if (scene!=current_scene_) { current_scene_=scene;cursor_=0; }
    auto& d=*device_;
    if (auto* gpu=hardware()) gpu->begin_gpu_frame();
    d.reset_state();d.clear(7,0xFF000000u,1.f,0);
    d.set_render_state(RS_ZENABLE,0);d.set_render_state(RS_ZWRITEENABLE,0);
    d.set_render_state(RS_LIGHTING,0);d.set_render_state(RS_CULLMODE,CULL_NONE);
    d.set_render_state(RS_ALPHABLENDENABLE,1);d.set_render_state(RS_SRCBLEND,5);d.set_render_state(RS_DESTBLEND,6);
    d.set_texture_stage_state(0,1,4);d.set_texture_stage_state(0,2,2);d.set_texture_stage_state(0,3,0);
    d.set_texture_stage_state(0,4,4);d.set_texture_stage_state(0,5,2);d.set_texture_stage_state(0,6,0);
    d.set_texture_stage_state(1,1,1);
    d.set_sampler_state(0,SAMP_ADDRESSU,3);d.set_sampler_state(0,SAMP_ADDRESSV,3);
    d.set_fvf(0x144u);
    const auto& s=pack_.scenes[scene];
    std::vector<platform::GameUiDraw> draws;
    if (!animation_.animation.empty()) {
        if (!platform::game_ui_scene_frame_draws(animation_,s.token&0xffffu,cursor_,draws,&error)) return false;
        if (draws.size()!=s.draw_count) return reject(error,"START animated draw count changed");
    } else {
        std::vector<const platform::FrontendPreviewDraw*> ordered;
        for(std::size_t i=s.first_draw;i<std::size_t(s.first_draw)+s.draw_count;++i) ordered.push_back(&pack_.draws[i]);
        std::stable_sort(ordered.begin(),ordered.end(),[](const auto* a,const auto* b){return a->layer_order<b->layer_order;});
        for (const auto* draw:ordered) {
            platform::GameUiDraw pose;
            pose.texture=draw->source_texture;pose.crop=draw->crop;pose.corners=draw->corners;
            draws.push_back(pose);
        }
    }
    struct Vertex {float x,y,z,rhw;std::uint32_t color;float u,v;};
    float last_frame=0;
    for(const auto& draw:draws) {
        last_frame=std::max(last_frame,float(std::max<int>(0,draw.last_frame)));
        const auto found=textures_.find(draw.texture);
        if (found==textures_.end()) return reject(error,"START animation references a missing texture");
        const auto& t=found->second;
        if (draw.crop[0]>draw.crop[2] || draw.crop[1]>draw.crop[3] || draw.crop[2]>t.width || draw.crop[3]>t.height ||
            !std::isfinite(draw.opacity) || draw.opacity<0 || draw.opacity>1)
            return reject(error,"Invalid START animated crop or opacity");
        for (const auto& corner:draw.corners) for (float v:corner)
            if (!std::isfinite(v)||std::fabs(v)>1000000.f) return reject(error,"Invalid START animated vertex");
        if (!draw.visible) continue;
        d.set_texture(0,t.handle);
        const auto alpha=static_cast<std::uint32_t>(std::lround(draw.opacity*255.f));
        Vertex vertices[4];
        for(unsigned i=0;i<4;++i) {
            const bool right=i==1||i==2,bottom=i>=2;
            vertices[i]={draw.corners[i][0]*float(width_)/s.width,
                         draw.corners[i][1]*float(height_)/s.height,0,1,(alpha<<24u)|0x00ffffffu,
                         float(draw.crop[right?2:0])/t.width,
                         1.f-float(draw.crop[bottom?3:1])/t.height};
        }
        d.draw_primitive_up(6,2,vertices,sizeof(Vertex));
    }
    if(const auto why=scene_output(d).scene_error();!why.empty())return reject(error,why);
    if (cursor_<last_frame) cursor_+=1.f;
    return true;
}
RgbaFrame LoadingScene::frame() const {
    if(!device_||hardware()) return {};
    return scene_output(*device_).cpu_frame();
}
}
