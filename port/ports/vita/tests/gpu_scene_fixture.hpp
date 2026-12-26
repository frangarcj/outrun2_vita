#pragma once
#include "platform/pc_d3d9_state.hpp"
#include "platform/pc_shader_programs.hpp"
#include <array>
#include <cstring>
#include <stdexcept>
#include <vector>

namespace outrun::vita::test {
struct PixelProbe {unsigned x,y;std::uint32_t argb;const char* label;};
inline std::vector<PixelProbe> gpu_scene_fixture(platform::PcD3D9Device& d) {
    using namespace platform::d3d9;
    struct Vertex {float x,y,z,rhw;std::uint32_t colour;float u,v,w;};
    auto quad=[&](float x,float y,float w,float h,std::uint32_t colour,float z=0.5f,
                  std::array<float,3> direction=std::array<float,3>{0,0,1},bool reverse=false) {
        Vertex v[]{{x-.5f,y-.5f,z,1,colour,direction[0],direction[1],direction[2]},
            {x+w-.5f,y-.5f,z,1,colour,direction[0],direction[1],direction[2]},
            {x-.5f,y+h-.5f,z,1,colour,direction[0],direction[1],direction[2]},
            {x+w-.5f,y+h-.5f,z,1,colour,direction[0],direction[1],direction[2]}};
        if(reverse){std::swap(v[0],v[1]);std::swap(v[2],v[3]);}
        d.set_fvf(0x10144);d.draw_primitive_up(5,2,v,sizeof(Vertex));
    };
    d.set_render_state(RS_CULLMODE,CULL_NONE);d.set_render_state(RS_ZENABLE,0);d.set_render_state(RS_ZWRITEENABLE,0);
    d.clear(7,0xFF101010u,1,0);
    const std::uint32_t colors[]{0xFFFF0000u,0xFF00FF00u,0xFF0000FFu,0xFFFFFF00u,0xFFFF00FFu,0xFF00FFFFu};
    const std::array<float,3> directions[]{{1,0,0},{-1,0,0},{0,1,0},{0,-1,0},{0,0,1},{0,0,-1}};
    const auto cube=d.create_cube_texture(8,1,1,21,0);
    if(!cube)throw std::runtime_error("Synthetic cube allocation failed");
    const auto cube_depth=d.create_depth_stencil_surface(8,8,75,0,0,0);
    d.set_depth_stencil_surface(cube_depth);
    for(unsigned f=0;f<6;++f){const auto s=d.get_cube_map_surface(cube,f,0);d.set_render_target(0,s);d.clear(1,colors[f],1,0);quad(0,0,8,8,colors[f]);d.release(s);}
    d.set_render_target(0,0xb0000001u);d.set_depth_stencil_surface(0xb0000002u);
    d.release(cube_depth);
    const std::uint32_t viewport[]{0,0,640,480,0,0x3f800000u};d.set_viewport(viewport);
    d.set_texture(0,cube);d.set_texture_stage_state(0,1,2);d.set_texture_stage_state(0,2,2);
    d.set_texture_stage_state(0,4,2);d.set_texture_stage_state(0,5,2);d.set_texture_stage_state(1,1,1);
    d.set_sampler_state(0,SAMP_ADDRESSU,3);d.set_sampler_state(0,SAMP_ADDRESSV,3);
    d.set_sampler_state(0,SAMP_MINFILTER,1);d.set_sampler_state(0,SAMP_MAGFILTER,1);d.set_sampler_state(0,SAMP_MIPFILTER,0);
    std::vector<PixelProbe> probes;
    const char* labels[]{"cube +X","cube -X","cube +Y","cube -Y","cube +Z","cube -Z"};
    for(unsigned f=0;f<6;++f){quad(12+f*104,30,92,92,0xffffffffu,.5f,directions[f]);probes.push_back({58+f*104,76,colors[f],labels[f]});}
    d.set_texture(0,0);d.release(cube);d.set_texture_stage_state(0,2,0);d.set_texture_stage_state(0,5,0);
    // Depth: the final yellow rectangle must stay behind the red one.
    d.set_render_state(RS_ZENABLE,1);d.set_render_state(RS_ZWRITEENABLE,1);d.set_render_state(RS_ZFUNC,CMP_LESSEQUAL);
    quad(12,180,132,92,0xff0000ffu,.8f);quad(12,180,132,92,0xffff0000u,.2f);quad(12,180,132,92,0xffffff00u,.6f);
    probes.push_back({78,226,0xffff0000u,"depth"});d.set_render_state(RS_ZENABLE,0);d.set_render_state(RS_ZWRITEENABLE,0);
    // Alpha discard and a subsequent opaque draw.
    d.set_render_state(RS_ALPHATESTENABLE,1);d.set_render_state(RS_ALPHAFUNC,CMP_GREATER);d.set_render_state(RS_ALPHAREF,200);
    quad(164,180,132,92,0x7fff0000u);quad(164,180,66,92,0xff00ff00u);
    probes.push_back({190,226,0xff00ff00u,"alpha accepts"});probes.push_back({265,226,0xff101010u,"alpha discards"});d.set_render_state(RS_ALPHATESTENABLE,0);
    // Source-alpha blending in RGB.
    quad(316,180,132,92,0xff0000ffu);d.set_render_state(RS_ALPHABLENDENABLE,1);
    d.set_render_state(RS_SRCBLEND,5);d.set_render_state(RS_DESTBLEND,6);quad(316,180,132,92,0x80ff0000u);
    probes.push_back({382,226,0xff80007fu,"alpha blending"});d.set_render_state(RS_ALPHABLENDENABLE,0);
    // Stencil mask: no colour writes while authoring the left-half mask.
    d.set_render_state(RS_STENCILENABLE,1);d.set_render_state(56,CMP_ALWAYS);d.set_render_state(57,1);
    d.set_render_state(58,255);d.set_render_state(59,255);d.set_render_state(55,3);d.set_render_state(RS_COLORWRITEENABLE,0);
    quad(468,180,66,92,0xffffffffu);d.set_render_state(RS_COLORWRITEENABLE,15);d.set_render_state(56,CMP_EQUAL);d.set_render_state(55,1);
    quad(468,180,132,92,0xff00ffffu);d.set_render_state(RS_STENCILENABLE,0);
    probes.push_back({495,226,0xff00ffffu,"stencil accepts"});probes.push_back({570,226,0xff101010u,"stencil rejects"});
    // Both winding directions, accepted and rejected under each D3D cull mode.
    d.set_render_state(RS_CULLMODE,CULL_CCW);quad(12,330,132,92,0xffff0000u);
    quad(164,330,132,92,0xff00ff00u,.5f,{0,0,1},true);
    d.set_render_state(RS_CULLMODE,CULL_CW);quad(316,330,132,92,0xff0000ffu);
    quad(468,330,132,92,0xffffff00u,.5f,{0,0,1},true);
    probes.push_back({78,376,0xffff0000u,"CCW cull accepts"});probes.push_back({230,376,0xff101010u,"CCW cull rejects"});
    probes.push_back({382,376,0xff101010u,"CW cull rejects"});probes.push_back({534,376,0xffffff00u,"CW cull accepts"});
    d.set_render_state(RS_CULLMODE,CULL_NONE);
    // Synthetic DDS blocks: exercise native compressed color and alpha,
    // independently of the reference decoder's loading-pack conversion.
    for(unsigned kind=0;kind<4;++kind){
        const unsigned x=12+kind*152;d.set_texture(0,0);d.set_texture_stage_state(0,2,0);d.set_texture_stage_state(0,5,0);
        quad(x,440,132,28,0xff0000ffu);
        std::vector<std::uint8_t> dds(128+(kind<2?8:16));
        auto word=[&](unsigned at,std::uint32_t v){std::memcpy(dds.data()+at,&v,4);};
        word(0,0x20534444);word(4,124);word(12,4);word(16,4);word(28,1);word(76,32);word(80,4);
        word(84,kind<2?0x31545844u:kind==2?0x33545844u:0x35545844u);word(108,0x1000);
        const unsigned color=kind<2?128:136;
        if(kind==1){dds[color+2]=0xff;dds[color+3]=0xff;word(color+4,0xffffffffu);}
        else{dds[color]=0;dds[color+1]=0xf8;}
        if(kind==2)for(unsigned i=0;i<8;++i)dds[128+i]=0x88;
        if(kind==3)dds[128]=128;
        platform::PcTextureFileRequest request{};request.data=dds.data();request.size=dds.size();request.mip_levels=1;
        const auto texture=d.create_texture_from_file(request);if(!texture)throw std::runtime_error("Synthetic DDS allocation failed");
        d.set_texture(0,texture);d.set_texture_stage_state(0,2,2);d.set_texture_stage_state(0,5,2);
        d.set_render_state(RS_ALPHABLENDENABLE,1);d.set_render_state(RS_SRCBLEND,5);d.set_render_state(RS_DESTBLEND,6);
        if(kind==2){
            const float matrix[]{33,0,0,0,0,7,0,0,0,0,1,0,float(x)-.5f,439.5f,0,1};
            auto* sprite=d.sprite();if(!sprite)throw std::runtime_error("Synthetic sprite unavailable");
            sprite->set_transform(matrix);sprite->begin(0x10);sprite->draw(texture,nullptr,nullptr,nullptr,0xffffffffu);sprite->end();
        }else quad(x,440,132,28,0xffffffffu);
        d.set_render_state(RS_ALPHABLENDENABLE,0);d.set_texture(0,0);d.release(texture);
        const std::uint32_t expected[]{0xffff0000u,0xff0000ffu,0xff880077u,0xff80007fu};
        const char* names[]{"BC1 opaque","BC1 transparent","BC2 alpha","BC3 alpha"};
        probes.push_back({x+66,454,expected[kind],names[kind]});
    }
    // Synthetic token identifiers select the existing recovered arithmetic
    // functions without reading an executable or copying its shader bytes.
    for(std::size_t b=0;b<platform::PcShaderBlobCount;++b){const auto& blob=platform::PcShaderBlobs[b];
        for(unsigned i=0;i<blob.token_count;++i)platform::PcShaderBlobTokens[blob.token_offset+i]=0x40000000u+blob.token_offset+i;}
    // Give two synthetic vertex identifiers real DCL records. These are
    // fixture tokens, not recovered executable bytes; blob arithmetic is unchanged.
    for(std::size_t b=0;b<platform::PcShaderBlobCount;++b){const auto& blob=platform::PcShaderBlobs[b];
        if(blob.version!=0xfffe0101u||(blob.index!=69&&blob.index!=71))continue;
        if(blob.token_count<9)throw std::runtime_error("Synthetic VS descriptor too short");
        auto* t=platform::PcShaderBlobTokens+blob.token_offset;
        const unsigned usages[]{0,10,5},regs[]{0,5,7};
        for(unsigned i=0;i<3;++i){t[3*i]=31;t[3*i+1]=0x80000000u|usages[i];t[3*i+2]=0x90000000u|regs[i];}
    }
    auto shader=[&](std::uint32_t version,std::initializer_list<unsigned> ids){
        std::vector<std::uint32_t> tokens{version};
        for(auto id:ids){const platform::PcShaderBlob* found=nullptr;
            for(std::size_t b=0;b<platform::PcShaderBlobCount;++b)if(platform::PcShaderBlobs[b].version==version&&platform::PcShaderBlobs[b].index==id)found=&platform::PcShaderBlobs[b];
            if(!found||!found->token_count)throw std::runtime_error("Missing synthetic shader descriptor");
            tokens.insert(tokens.end(),platform::PcShaderBlobTokens+found->token_offset,platform::PcShaderBlobTokens+found->token_offset+found->token_count);}
        tokens.push_back(0xffff);const auto h=version==0xfffe0101u?d.create_vertex_shader(tokens.data()):d.create_pixel_shader(tokens.data());if(!h)throw std::runtime_error("Synthetic pixel program rejected");return h;
    };
    const auto white=d.create_texture(4,4,1,0,21,0),surface=d.get_surface_level(white,0);
    unsigned pitch=0;auto* bits=d.lock_rect(surface,pitch);if(!bits||pitch!=16)throw std::runtime_error("Synthetic white texture lock");
    for(unsigned i=0;i<16;++i){const std::uint32_t px=0x80ffffffu;std::memcpy(bits+i*4,&px,4);}d.unlock_rect(surface);d.release(surface);
    const std::uint32_t shaders[]{shader(0xffff0101u,{0}),shader(0xffff0101u,{1}),shader(0xffff0104u,{2,15,37,43}),shader(0xffff0101u,{12,35})};
    const float constants[]{.25f,.5f,.75f,1};d.set_pixel_shader_constant_f(6,constants,1);
    for(unsigned i=0;i<4;++i){const unsigned x=12+i*152;
        d.set_pixel_shader(0);d.set_texture(0,0);d.set_texture_stage_state(0,2,0);d.set_texture_stage_state(0,5,0);quad(x,134,132,28,0xff0000ffu);
        d.set_pixel_shader(shaders[i]);d.set_texture(i==3?3:0,i==0?0:white);
        d.set_sampler_state(3,SAMP_MINFILTER,1);d.set_sampler_state(3,SAMP_MAGFILTER,1);d.set_sampler_state(3,SAMP_MIPFILTER,0);
        d.set_render_state(RS_ALPHABLENDENABLE,i==1||i==2);quad(x,134,132,28,i==0?0xff20e060u:i==1?0xff204060u:0xffffffffu);
        d.set_render_state(RS_ALPHABLENDENABLE,0);d.set_pixel_shader(0);d.set_texture(0,0);d.set_texture(3,0);d.release(shaders[i]);
        const std::uint32_t expected[]{0xff20e060u,0xff1020afu,0xff8080ffu,0xff4080bfu};
        const char* names[]{"PS1.1 diffuse","PS1.1 texture alpha","PS1.4 texture alpha","PS1.1 PC6 array constant"};
        probes.push_back({x+66,148,expected[i],names[i]});
    }
    d.release(white);
    // Authored compressed mip chains must preserve the base image when
    // native storage grows. The base also distinguishes block layout/alpha.
    for(unsigned kind=0;kind<2;++kind){
        std::vector<std::uint8_t> dds(128);auto word=[&](unsigned at,std::uint32_t v){std::memcpy(dds.data()+at,&v,4);};
        word(0,0x20534444);word(4,124);word(12,128);word(16,512);word(28,10);word(76,32);word(80,4);word(84,kind?0x35545844u:0x33545844u);word(108,0x1000);
        for(unsigned level=0;level<10;++level){const auto w=std::max(1u,512u>>level),h=std::max(1u,128u>>level);
          for(unsigned y=0;y<(h+3)/4;++y)for(unsigned x=0;x<(w+3)/4;++x){
            std::array<std::uint8_t,16> block{};const bool opaque=level!=0,transparent=level==0&&x>=64;
            if(kind){block[0]=opaque?255:transparent?0:128;block[1]=block[0];}
            else for(unsigned a=0;a<8;++a)block[a]=opaque?255:transparent?0:0x88;
            const unsigned color=opaque?0x07e0:0xf800;block[8]=color&255;block[9]=color>>8;
            dds.insert(dds.end(),block.begin(),block.end());
          }
        }
        // A base-sized free hole followed by a live texture forces native
        // mip growth to relocate instead of relying on an in-place realloc.
        std::vector<std::uint8_t> base(dds.begin(),dds.begin()+128+512*128);const std::uint32_t one=1;std::memcpy(base.data()+28,&one,4);
        platform::PcTextureFileRequest request{};request.data=base.data();request.size=base.size();request.mip_levels=1;
        const auto hole=d.create_texture_from_file(request),blocker=d.create_texture_from_file(request);d.release(hole);
        request.data=dds.data();request.size=dds.size();request.mip_levels=10;
        const auto texture=d.create_texture_from_file(request);if(!texture)throw std::runtime_error("Synthetic mip chain rejected");
        for(unsigned half=0;half<2;++half){const unsigned x=12+(kind+half*2)*152;
            d.set_texture(0,0);d.set_texture_stage_state(0,2,0);d.set_texture_stage_state(0,5,0);quad(x,288,132,28,0xff0000ffu);
            d.set_texture(0,texture);d.set_texture_stage_state(0,2,2);d.set_texture_stage_state(0,5,2);d.set_render_state(RS_ALPHABLENDENABLE,1);
            quad(x,288,132,28,0xffffffffu,.5f,{half?.9f:.1f,.1f,1});d.set_render_state(RS_ALPHABLENDENABLE,0);d.set_texture(0,0);
            probes.push_back({x+66,302,half?0xff0000ffu:kind?0xff80007fu:0xff880077u,half?"compressed mip chain transparent base":"compressed mip chain opaque base"});
        }
        // Extreme minification must select the final authored 1x1 mip,
        // whose storage still consists of a full compressed 4x4 block.
        struct UV {float x,y,z,w;std::uint32_t c;float u,v;};const float y=288+kind*24;
        const UV tiny[]{{619.5f,y-.5f,.5f,1,0xffffffffu,0,0},{635.5f,y-.5f,.5f,1,0xffffffffu,65536,0},
            {619.5f,y+15.5f,.5f,1,0xffffffffu,0,65536},{635.5f,y+15.5f,.5f,1,0xffffffffu,65536,65536}};
        d.set_texture(0,texture);d.set_sampler_state(0,SAMP_MIPFILTER,1);d.set_fvf(0x144);d.draw_primitive_up(5,2,tiny,sizeof(UV));
        probes.push_back({628,unsigned(y)+8,0xff00ff00u,"compressed final 1x1 mip"});d.set_sampler_state(0,SAMP_MIPFILTER,0);d.set_texture(0,0);
        d.release(texture);d.release(blocker);
    }
    // One D3D depth surface must keep its contents across distinct color
    // targets. A per-FBO hidden depth allocation cannot satisfy this.
    const auto a=d.create_texture(8,8,1,1,21,0),b=d.create_texture(8,8,1,1,21,0),depth=d.create_depth_stencil_surface(8,8,75,0,0,0);
    const auto sa=d.get_surface_level(a,0),sb=d.get_surface_level(b,0);
    d.set_depth_stencil_surface(depth);d.set_render_target(0,sa);d.set_render_state(RS_ZENABLE,1);d.set_render_state(RS_ZWRITEENABLE,1);d.set_render_state(RS_ZFUNC,CMP_LESSEQUAL);
    d.set_texture_stage_state(0,2,0);d.set_texture_stage_state(0,5,0);d.clear(7,0xff000000u,1,0);quad(0,0,8,8,0xffff0000u,.2f);
    d.set_render_target(0,sb);d.clear(1,0xff0000ffu,1,0);quad(0,0,8,8,0xffffff00u,.6f);quad(4,0,4,8,0xff00ff00u,.1f);
    d.set_render_target(0,0xb0000001u);d.set_depth_stencil_surface(0xb0000002u);d.set_viewport(viewport);
    d.set_render_state(RS_ZENABLE,0);d.set_render_state(RS_ZWRITEENABLE,0);d.set_texture(0,b);d.set_texture_stage_state(0,2,2);d.set_texture_stage_state(0,5,2);
    d.set_sampler_state(0,SAMP_MINFILTER,1);d.set_sampler_state(0,SAMP_MAGFILTER,1);
    quad(12,10,132,12,0xffffffffu,.5f,{.25f,.5f,1});quad(164,10,132,12,0xffffffffu,.5f,{.75f,.5f,1});
    probes.push_back({78,16,0xff0000ffu,"shared depth rejects farther fragment"});probes.push_back({230,16,0xff00ff00u,"shared depth accepts nearer fragment"});
    d.set_texture(0,0);d.release(sa);d.release(sb);d.release(a);d.release(b);d.release(depth);
    // Authored RGBA mips must not be replaced by generated levels. The
    // rectangular chain continues through 4x1, 2x1 and the final 1x1 image.
    {
        std::vector<std::uint8_t> dds(128);
        auto word=[&](unsigned at,std::uint32_t value){std::memcpy(dds.data()+at,&value,4);};
        word(0,0x20534444);word(4,124);word(12,128);word(16,512);word(28,10);
        word(76,32);word(80,0x41);word(88,32);word(92,0xff0000);word(96,0xff00);word(100,0xff);word(104,0xff000000);word(108,0x401008);
        for(unsigned l=0;l<10;++l){
            const auto count=std::max(1u,512u>>l)*std::max(1u,128u>>l);
            const std::uint32_t pixel=l==0?0x80ff0000u:l==9?0xff00ff00u:0xff0000ffu;
            const auto start=dds.size();dds.resize(start+count*4);
            for(unsigned j=0;j<count;++j)std::memcpy(dds.data()+start+j*4,&pixel,4);
        }
        platform::PcTextureFileRequest request{};request.data=dds.data();request.size=dds.size();request.mip_levels=10;
        const auto texture=d.create_texture_from_file(request);if(!texture)throw std::runtime_error("Synthetic RGBA mip chain rejected");
        d.set_render_state(RS_ALPHATESTENABLE,0);d.set_render_state(RS_ALPHABLENDENABLE,0);
        d.set_texture_stage_state(0,2,0);d.set_texture_stage_state(0,5,0);quad(316,4,64,24,0xff0000ffu);
        d.set_texture(0,texture);d.set_texture_stage_state(0,2,2);d.set_texture_stage_state(0,5,2);
        d.set_sampler_state(0,SAMP_MINFILTER,1);d.set_sampler_state(0,SAMP_MAGFILTER,1);d.set_sampler_state(0,SAMP_MIPFILTER,0);
        d.set_render_state(RS_ALPHABLENDENABLE,1);quad(316,4,64,24,0xffffffffu,.5f,{.5f,.5f,1});d.set_render_state(RS_ALPHABLENDENABLE,0);
        probes.push_back({348,16,0xff80007fu,"RGBA mip growth preserves base alpha"});
        struct UV {float x,y,z,w;std::uint32_t c;float u,v;};
        auto minified=[&](float x,float width,float extent){
            const UV v[]{{x-.5f,3.5f,.5f,1,0xffffffffu,0,0},{x+width-.5f,3.5f,.5f,1,0xffffffffu,extent,0},
                {x-.5f,27.5f,.5f,1,0xffffffffu,0,extent},{x+width-.5f,27.5f,.5f,1,0xffffffffu,extent,extent}};
            d.set_fvf(0x144);d.draw_primitive_up(5,2,v,sizeof(UV));
        };
        d.set_sampler_state(0,SAMP_MIPFILTER,1);minified(384,64,16);minified(468,132,65536);
        probes.push_back({416,16,0xff0000ffu,"RGBA authored rectangular 4x1 mip"});
        probes.push_back({534,16,0xff00ff00u,"RGBA authored final 1x1 mip"});
        d.set_sampler_state(0,SAMP_MIPFILTER,0);d.set_texture(0,0);d.release(texture);
    }
    // Real indexed draws: raw buffers, generated GPU VS, packed constants,
    // base/start offsets, BGRA, float inputs and writes while old data is in flight.
    {
        struct Raw {float x,y,z,w;std::uint32_t c;};
        const Raw vertices[]{{-9,-9,.5f,1,0}, {0,0,.5f,1,0xff2040e0u},{1,0,.5f,1,0xff2040e0u},
            {0,1,.5f,1,0xff2040e0u},{1,1,.5f,1,0xff2040e0u}};
        const std::uint16_t indices[]{99,99,0,1,2,2,1,3};
        const auto vb=d.create_vertex_buffer(sizeof vertices+16,0,0,0),ib=d.create_index_buffer(sizeof indices,0,101,0);
        auto write=[&](unsigned h,unsigned at,const void* data,unsigned size){auto* p=d.lock(h,at,size,0);if(!p)throw std::runtime_error("Synthetic indexed lock");std::memcpy(p,data,size);d.unlock(h);};
        write(vb,16,vertices,sizeof vertices);write(ib,0,indices,sizeof indices);
        const platform::PcVertexElement elems[]{{0,0,3,0,0,0},{0,16,4,0,10,0},{platform::PcDeclEndStream,0,17,0,0,0}};
        const auto decl=d.create_vertex_declaration(elems),vs69=shader(0xfffe0101u,{69}),vs71=shader(0xfffe0101u,{71});
        d.set_vertex_declaration(decl);d.set_stream_source(0,vb,16,sizeof(Raw));d.set_indices(ib);
        d.set_texture_stage_state(0,2,0);d.set_texture_stage_state(0,5,0);d.set_pixel_shader(0);
        d.set_render_state(RS_CULLMODE,CULL_NONE);d.set_render_state(RS_ZENABLE,0);d.set_render_state(RS_ALPHABLENDENABLE,0);
        const float one[]{1,1,1,1};d.set_vertex_shader_constant_f(10,one,1);
        const std::uint32_t expected[]{0xffff0000u,0xff00ff00u,0xff2040e0u,0xff2040e0u,0xffffff00u,0xff00ffffu,0xff101010u,0xffff00ffu,0xff101010u,0xff00ff00u,0xffff0000u,0xffff0000u};
        const char* names[]{"GPU VS packed constants","GPU VS constant update","GPU VS BGRA list","GPU VS indexed strip",
            "GPU VS buffer generation yellow","GPU VS buffer generation cyan","GPU VS near clipping","GPU VS float colour","GPU VS far clipping","GPU VS partial near clipping","GPU VS depth","GPU VS winding"};
        for(unsigned i=0;i<12;++i){
            const unsigned x=12+(i%8)*78,y=i<8?164:274;
            d.set_vertex_declaration(decl);d.set_stream_source(0,vb,16,sizeof(Raw));
            const float matrix[]{120.f/640,0,0,float(2*x)/640-1, 0,-24.f/480,0,1-float(2*y)/480, 0,0,1,0, 0,0,0,1};
            d.set_vertex_shader_constant_f(64,matrix,4);
            const float red[]{1,0,0,1},green[]{0,1,0,1};
            d.set_vertex_shader_constant_f(18,i==0?red:i==1?green:one,1);
            d.set_vertex_shader(i<2?vs69:vs71);
            if(i==3){const std::uint16_t strip[]{99,99,0,1,2,3};write(ib,0,strip,sizeof strip);}
            if(i==4){write(ib,0,indices,sizeof indices);for(unsigned k=1;k<5;++k){const unsigned c=0xffffff00u;write(vb,16+k*sizeof(Raw)+16,&c,4);}}
            if(i==5)for(unsigned k=1;k<5;++k){const unsigned c=0xff00ffffu;write(vb,16+k*sizeof(Raw)+16,&c,4);}
            if(i==6)for(unsigned k=1;k<5;++k){const float z=-.5f;write(vb,16+k*sizeof(Raw)+8,&z,4);}
            if(i>=8){
                for(unsigned k=1;k<5;++k){
                    const float z=i==8?1.5f:i==9?(k==1||k==3?-.5f:.5f):i==10?.2f:.5f;
                    const unsigned c=i==9?0xff00ff00u:0xffff0000u;
                    write(vb,16+k*sizeof(Raw)+8,&z,4);write(vb,16+k*sizeof(Raw)+16,&c,4);
                }
                d.set_render_state(RS_ZENABLE,i==10);d.set_render_state(RS_ZWRITEENABLE,i==10);d.set_render_state(RS_ZFUNC,CMP_LESSEQUAL);
                d.set_render_state(RS_CULLMODE,i==11?CULL_CCW:CULL_NONE);
            }
            if(i==7){
                struct FloatRaw {float x,y,z,w,r,g,b,a;};
                const FloatRaw f[]{{0,0,.5f,1,1,0,1,1},{1,0,.5f,1,1,0,1,1},{0,1,.5f,1,1,0,1,1},{1,1,.5f,1,1,0,1,1}};
                const auto fv=d.create_vertex_buffer(sizeof f,0,0,0);write(fv,0,f,sizeof f);
                const platform::PcVertexElement fd[]{{0,0,3,0,0,0},{0,16,3,0,10,0},{platform::PcDeclEndStream,0,17,0,0,0}};
                const auto fh=d.create_vertex_declaration(fd);d.set_vertex_declaration(fh);d.set_stream_source(0,fv,0,sizeof(FloatRaw));
                d.draw_indexed_primitive(4,0,0,4,2,2);d.release(fh);d.release(fv);
            }else d.draw_indexed_primitive(i==3?5:4,1,0,4,2,2);
            if(i==10){
                for(unsigned k=1;k<5;++k){const float z=.6f;const unsigned c=0xffffff00u;write(vb,16+k*sizeof(Raw)+8,&z,4);write(vb,16+k*sizeof(Raw)+16,&c,4);}
                d.draw_indexed_primitive(4,1,0,4,2,2);
            }
            probes.push_back({x+(i==9?45:30),y+6,expected[i],names[i]});
            if(i==9)probes.push_back({x+15,y+6,0xff101010u,"GPU VS partial near rejects"});
        }
        d.set_vertex_shader(0);d.set_vertex_declaration(0);d.set_indices(0);d.set_stream_source(0,0,0,0);
        d.release(decl);d.release(vs69);d.release(vs71);d.release(vb);d.release(ib);
    }
    // Immediate raw FVF data: GPU transform, reciprocal W, fog, original
    // shader inputs, fan topology, near clipping and nonzero viewport origin.
    {
        const auto v69=shader(0xfffe0101u,{69}),v71=shader(0xfffe0101u,{71});
        d.set_texture(0,0);d.set_pixel_shader(0);d.set_render_state(RS_CULLMODE,CULL_NONE);d.set_render_state(RS_ZENABLE,0);d.set_render_state(RS_ZWRITEENABLE,0);
        d.set_render_state(RS_ALPHABLENDENABLE,0);d.set_render_state(RS_FOGENABLE,0);d.set_render_state(RS_SPECULARENABLE,0);
        d.set_texture_stage_state(0,2,0);d.set_texture_stage_state(0,5,0);
        const unsigned expected[]{0xffff0000u,0xffffffffu,0xff00ff00u,0xff80007fu,0xff00ffffu,0xffff00ffu,0xff00ffffu,0xffffff00u};
        const char* labels[]{"UP XYZ matrix fan","UP default diffuse","UP RHW reciprocal and padding","UP specular alpha fog","UP recovered BGRA shader","UP recovered constant shader","UP XYZ partial near clip","UP nonzero viewport"};
        for(unsigned i=0;i<8;++i){
            const unsigned x=12+78*i;const float y=424;
            const float world[]{120.f/640,0,0,0,0,-24.f/480,0,0,0,0,1,0,float(2*x)/640-1,1-2*y/480,0,1};
            d.set_transform(0x100,world);d.set_vertex_shader(0);
            if(i<2||i==4||i==5||i==6){
                struct P {float x,y,z;unsigned colour;};
                P q[]{{0,0,.5f,0xffff0000u},{1,0,.5f,0xffff0000u},{0,1,.5f,0xffff0000u},{1,1,.5f,0xffff0000u}};
                if(i==4||i==5){
                    const float matrix[]{120.f/640,0,0,float(2*x)/640-1,0,-24.f/480,0,1-2*y/480,0,0,1,0,0,0,0,1};
                    const float one[]{1,1,1,1},magenta[]{1,0,1,1};d.set_vertex_shader_constant_f(64,matrix,4);d.set_vertex_shader_constant_f(10,one,1);d.set_vertex_shader_constant_f(18,i==5?magenta:one,1);
                    for(auto& v:q)v.colour=0xff00ffffu;d.set_vertex_shader(i==4?v71:v69);
                }
                if(i==6)for(auto& v:q){v.z=v.x==0?-.5f:.5f;v.colour=0xff00ffffu;}
                d.set_fvf(i==1||i==5?2:0x42);
                if(i==0){std::swap(q[2],q[3]);d.draw_primitive_up(6,2,q,sizeof(P));}
                else d.draw_primitive_up(5,2,q,sizeof(P));
            }else{
                struct P {float x,y,z,w,nx,ny,nz,point_size;unsigned diffuse,specular;};
                const float weights[]{.5f,2,1,.75f};P q[4];
                for(unsigned k=0;k<4;++k)q[k]={float(x+(k&1)*60)-.5f,y+float((k>>1)*12)-.5f,.5f,weights[k],0,0,1,3,i==2?0xff00ff00u:i==3?0xffff0000u:0xffffff00u,0x80000000u};
                d.set_fvf(i==3?0xf4:0x74);
                if(i==3){d.set_render_state(RS_FOGENABLE,1);d.set_render_state(RS_FOGCOLOR,0xff0000ffu);d.set_render_state(RS_FOGTABLEMODE,0);}
                if(i==7){const unsigned vp[]{500,400,140,80,0x3e99999a,0x3f4ccccd};d.set_viewport(vp);}
                d.draw_primitive_up(5,2,q,sizeof(P));d.set_render_state(RS_FOGENABLE,0);
                d.set_viewport(viewport);
            }
            probes.push_back({x+(i==6?45:30),430,expected[i],labels[i]});
            if(i==6)probes.push_back({x+15,430,0xff101010u,"UP partial near rejects"});
        }
        d.set_vertex_shader(0);d.release(v69);d.release(v71);
    }
    // Distinct shader handles can share one linked native program. Returning
    // to the first handle must restore its constants, including after a clear
    // on a different framebuffer. Snapshots belong to the actual GL program.
    {
        const auto first=shader(0xffff0101u,{12,35}),second=shader(0xffff0101u,{12,35});
        const auto texture=d.create_texture(4,4,1,0,21,0),surface=d.get_surface_level(texture,0);
        unsigned pitch=0;auto* bits=d.lock_rect(surface,pitch);if(!bits||pitch!=16)throw std::runtime_error("Uniform-cache white texture lock");
        for(unsigned k=0;k<16;++k){const unsigned white=0xffffffffu;std::memcpy(bits+k*4,&white,4);}d.unlock_rect(surface);d.release(surface);
        const auto rt=d.create_texture(4,4,1,1,21,0),rs=d.get_surface_level(rt,0);
        d.set_render_state(RS_CULLMODE,CULL_NONE);d.set_render_state(RS_ZENABLE,0);d.set_render_state(RS_ZWRITEENABLE,0);d.set_render_state(RS_FOGENABLE,0);
        d.set_render_state(RS_ALPHABLENDENABLE,0);d.set_texture(3,texture);d.set_sampler_state(3,SAMP_MINFILTER,1);d.set_sampler_state(3,SAMP_MAGFILTER,1);d.set_sampler_state(3,SAMP_MIPFILTER,0);
        for(unsigned i=0;i<3;++i){
            const float red[]{1,0,0,1},green[]{0,1,0,1};d.set_pixel_shader(i==1?second:first);d.set_pixel_shader_constant_f(6,i==1?green:red,1);
            quad(12+i*78,318,60,8,0xffffffffu);probes.push_back({42+i*78,322,i==1?0xff00ff00u:0xffff0000u,"shared native program restores PC6"});
            if(i==0){
                d.set_depth_stencil_surface(0);d.set_render_target(0,rs);d.clear(1,0xffabcdefu,1,0);
                d.set_render_target(0,0xb0000001u);d.set_depth_stencil_surface(0xb0000002u);d.set_viewport(viewport);
            }
        }
        d.set_pixel_shader(0);d.set_texture(3,0);d.release(first);d.release(second);d.release(texture);d.release(rs);d.release(rt);
    }
    // Retail unlit XYZ+colour point sprites: projection/size in the native VS.
    // D3D9 permits sprites whose centres are outside XY but overlap the viewport.
    {
        const float identity[]{1,0,0,0,0,1,0,0,0,0,1,0,0,0,0,1};
        d.set_transform(0x100,identity);d.set_transform(2,identity);d.set_transform(3,identity);d.set_viewport(viewport);
        d.set_vertex_shader(0);d.set_pixel_shader(0);
        d.set_render_state(RS_ZENABLE,0);d.set_render_state(RS_ZWRITEENABLE,0);d.set_render_state(RS_FOGENABLE,0);
        d.set_render_state(RS_ALPHABLENDENABLE,0);d.set_render_state(RS_ALPHATESTENABLE,0);d.set_render_state(RS_STENCILENABLE,0);d.set_render_state(RS_COLORWRITEENABLE,15);
        for(unsigned i=0;i<6;++i){d.set_texture(i,0);if(i<4){d.set_texture_stage_state(i,1,1);d.set_texture_stage_state(i,4,1);}}
        d.set_texture_stage_state(0,1,2);d.set_texture_stage_state(0,2,0);d.set_texture_stage_state(0,4,2);d.set_texture_stage_state(0,5,0);d.set_texture_stage_state(0,11,0);
        d.set_render_state(RS_CULLMODE,CULL_NONE);quad(248,306,376,36,0xff101010u);
        auto fbits=[](float f){unsigned u;std::memcpy(&u,&f,4);return u;};
        struct P {float x,y,z;unsigned colour;};
        auto point=[&](float x,float y,float z,unsigned c){P p{2*x/640-1,1-2*y/480,z,c};d.set_fvf(0x42);d.draw_primitive_up(1,1,&p,sizeof p);};
        auto size=[&](float input,float minimum,float maximum,bool scaled,float A,float B,float C){
            d.set_render_state(154,fbits(input));d.set_render_state(155,fbits(minimum));d.set_render_state(166,fbits(maximum));d.set_render_state(156,1);d.set_render_state(157,scaled);
            d.set_render_state(158,fbits(A));d.set_render_state(159,fbits(B));d.set_render_state(160,fbits(C));};
        auto plain=[&](unsigned c){P v[4];for(unsigned k=0;k<4;++k)v[k]={2*(602.f+(k&1)*12)/640-1,1-2*(316.f+((k>>1)&1)*12)/480,.5f,c};d.set_fvf(0x42);d.draw_primitive_up(5,2,v,sizeof(P));};
        plain(0xff00ffffu);
        // Retail uses an unlit colour-only FVF even with LIGHTING left enabled.
        d.set_render_state(137,1);
        // A triangle cull mode must not suppress point sprites.
        d.set_render_state(RS_CULLMODE,CULL_CW);
        size(16,1,64,false,1,0,0);point(280,322,.5f,0xffff0000u);probes.push_back({280,322,0xffff0000u,"fixed screen point size"});
        size(.04f,1,64,true,0,0,1);point(336,322,.5f,0xff00ff00u);probes.push_back({346,322,0xff00ff00u,"distance-scaled point interior"});probes.push_back({356,322,0xff101010u,"distance-scaled point extent"});
        size(.001f,16,64,true,0,0,1);point(392,322,.5f,0xff0000ffu);probes.push_back({398,322,0xff0000ffu,"point minimum clamp"});
        size(8,1,20,true,0,0,0);point(448,322,.5f,0xffffff00u);probes.push_back({456,322,0xffffff00u,"point zero attenuation maximum clamp"});probes.push_back({461,322,0xff101010u,"point maximum extent"});
        size(16,1,64,false,1,0,0);point(504,322,-.1f,0xff00ffffu);probes.push_back({504,322,0xff101010u,"point near-centre clipping"});
        point(-3,322,.5f,0xffff00ffu);probes.push_back({2,322,0xffff00ffu,"partial XY point with offscreen centre"});
        probes.push_back({639,322,0xff101010u,"presentation cannot wrap left-edge point to right"});
        point(528,322,1.1f,0xffffffffu);
        float behind[16];std::memcpy(behind,identity,sizeof behind);behind[15]=-1;d.set_transform(3,behind);
        point(528,322,.5f,0xffffffffu);d.set_transform(3,identity);
        probes.push_back({528,322,0xff101010u,"point far and nonpositive W rejection"});
        // Noncommuting world/view transforms and W=2 exercise matrix packing
        // and eye-distance sizing independently of the identity cases above.
        const float world[]{1,0,0,0,0,1,0,0,0,0,1,0,.1f,.2f,1,1};
        const float view[]{2,0,0,0,0,3,0,0,0,0,.5f,0,0,0,0,1};
        const float proj[]{1,0,0,0,0,1,0,0,0,0,.5f,0,-.3f,-1.283333333f,0,2};
        d.set_transform(0x100,world);d.set_transform(2,view);d.set_transform(3,proj);d.set_render_state(RS_CULLMODE,CULL_CCW);
        size(.02f,1,64,true,0,0,1);P transformed{0,0,1,0xffffff00u};d.set_fvf(0x42);d.draw_primitive_up(1,1,&transformed,sizeof transformed);
        probes.push_back({304,322,0xffffff00u,"point world/view/perspective transform"});probes.push_back({310,322,0xff101010u,"point transformed eye-distance extent"});
        d.set_transform(0x100,identity);d.set_transform(2,identity);d.set_transform(3,identity);
        const auto texture=d.create_texture(2,2,1,0,21,0),surface=d.get_surface_level(texture,0);unsigned pitch=0;auto* bits=d.lock_rect(surface,pitch);
        if(!bits||pitch!=8)throw std::runtime_error("Point texture lock");const unsigned pixels[]{0xffff0000u,0xff00ff00u,0xff0000ffu,0xffffff00u};std::memcpy(bits,pixels,16);d.unlock_rect(surface);d.release(surface);
        d.set_texture(0,texture);d.set_sampler_state(0,5,1);d.set_sampler_state(0,6,1);d.set_sampler_state(0,7,0);d.set_sampler_state(0,1,3);d.set_sampler_state(0,2,3);d.set_texture_stage_state(0,2,2);
        size(24,1,64,false,1,0,0);point(560,322,.5f,0xffffffffu);
        for(unsigned k=0;k<4;++k)probes.push_back({554+(k&1)*12,316+((k>>1)&1)*12,pixels[k],"point sprite generated texture coordinates"});
        size(16,1,64,false,1,0,0);d.set_render_state(156,0);point(584,322,.5f,0xffffffffu);probes.push_back({590,322,0xffff0000u,"point sprite disabled uses zero FVF texture coordinates"});
        d.set_texture(0,0);d.set_texture_stage_state(0,2,0);d.set_render_state(RS_CULLMODE,CULL_NONE);plain(0xffffffffu);probes.push_back({608,322,0xffffffffu,"return to same FVF triangle program"});d.release(texture);
    }
    // Clear history belongs to storage, not the current FBO or an alias handle.
    // Draws and CPU source writes must invalidate it before the same clear.
    {
        d.set_vertex_shader(0);d.set_pixel_shader(0);d.set_texture_stage_state(0,1,2);d.set_texture_stage_state(0,2,0);d.set_texture_stage_state(0,4,2);d.set_texture_stage_state(0,5,0);
        const auto a=d.create_texture(8,8,1,1,21,0),b=d.create_texture(8,8,1,1,21,0);
        const auto a0=d.get_surface_level(a,0),a1=d.get_surface_level(a,0),b0=d.get_surface_level(b,0);
        const auto shared_depth=d.create_depth_stencil_surface(8,8,75,0,0,0);
        const unsigned small[]{0,0,8,8,0,0x3f800000u};
        auto target=[&](unsigned h){d.set_texture(0,0);d.set_depth_stencil_surface(shared_depth);d.set_render_target(0,h);d.set_viewport(small);};
        auto sample=[&](unsigned x,unsigned texture,unsigned expected,const char* label){
            d.set_render_target(0,0xb0000001u);d.set_depth_stencil_surface(0xb0000002u);d.set_viewport(viewport);
            d.set_texture(0,texture);d.set_sampler_state(0,5,1);d.set_sampler_state(0,6,1);d.set_sampler_state(0,7,0);d.set_texture_stage_state(0,2,2);
            quad(float(x),350,24,12,0xffffffffu,.5f,{.5f,.5f,1});probes.push_back({x+12,356,expected,label});d.set_texture(0,0);d.set_texture_stage_state(0,2,0);
        };
        target(a0);d.clear(1,0xffff0000u,1,0);d.clear(1,0xffff0000u,1,0);
        target(a1);quad(0,0,8,8,0xff0000ffu);d.clear(1,0xffff0000u,1,0);
        sample(240,a,0xffff0000u,"clear after draw through aliased surface");
        unsigned pitch=0;auto* bytes=d.lock_rect(a0,pitch);if(!bytes||pitch!=32)throw std::runtime_error("Clear-history texture lock");
        const unsigned blue=0xff0000ffu;for(unsigned i=0;i<64;++i)std::memcpy(bytes+i*4,&blue,4);d.unlock_rect(a0);
        target(a1);d.clear(1,0xffff0000u,1,0);sample(320,a,0xffff0000u,"clear after CPU texture write");
        target(b0);d.clear(1,0xff00ff00u,1,0);
        target(a0);d.clear(1,0xff00ff00u,1,0);sample(400,a,0xff00ff00u,"clear identity survives shared-FBO attachment switch");
        d.release(a0);d.release(a1);d.release(b0);d.release(a);d.release(b);d.release(shared_depth);
    }
    // A recovered shader with a missing colour stream consumes the D3D
    // default (0,0,0,1), even after earlier coloured arrays and point programs.
    {
        // A high-contrast backing makes the known resampling boundary visible
        // to the unchanged reference-derived edge mask (black vs dark is 16).
        quad(472,312,20,20,0xffffffffu);
        const auto vs=shader(0xfffe0101u,{71});
        const float matrix[]{32.f/640,0,0,2*474.f/640-1,0,-32.f/480,0,1-2*314.f/480,0,0,1,0,0,0,0,1};
        const float one[]{1,1,1,1};d.set_vertex_shader_constant_f(64,matrix,4);d.set_vertex_shader_constant_f(10,one,1);
        d.set_vertex_shader(vs);d.set_fvf(2);
        struct XYZ {float x,y,z;};const XYZ q[]{{0,0,.5f},{1,0,.5f},{0,1,.5f},{1,1,.5f}};
        d.draw_primitive_up(5,2,q,sizeof(XYZ));
        probes.push_back({482,322,0xff000000u,"missing recovered colour input restores default"});
        d.set_vertex_shader(0);d.release(vs);
    }
    return probes;
}
}
