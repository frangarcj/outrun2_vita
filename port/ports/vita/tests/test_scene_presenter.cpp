#include "scene_presenter.hpp"
#include "platform/pc_soft_d3d9.hpp"
#include "gpu_scene_fixture.hpp"
#include "platform/pc_vertex_shader_setup.hpp"
#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <limits>
#include <stdexcept>

namespace {
unsigned checks = 0;
void check(bool v, const char* message) { ++checks; if (!v) throw std::runtime_error(message); }
struct Sink : outrun::vita::FrameSink {
    std::vector<std::uint8_t> pixels;
    unsigned calls{};
    bool reject{};
    bool present(const outrun::vita::RgbaFrame& f, std::string& error) override {
        if (reject) { error="injected display failure"; return false; }
        if (!outrun::vita::valid_frame(f)) { error="invalid frame"; return false; }
        ++calls; pixels.resize(std::size_t(f.width)*f.height*4u);
        for (unsigned y=0;y<f.height;++y)
            std::memcpy(pixels.data()+std::size_t(y)*f.width*4u,f.data+std::size_t(y)*f.pitch,std::size_t(f.width)*4u);
        return true;
    }
};
void external_raster_storage() {
    using Device = outrun::platform::PcSoftD3D9Device;
    struct Inspect final : Device {
        Inspect() : Device(7, 5) {}
        explicit Inspect(bool external) : Device(7, 5, external ? RasterStorage::External : RasterStorage::Cpu) {}
        bool owns_cpu_pixels() const { return cpu_raster_storage(); }
        void require_pixels() const { require_cpu_raster(); }
        std::array<std::size_t, 6> sizes() const {
            return {colour_.size(), depth_.size(), stencil_.size(), back_colour_.size(), back_depth_.size(), back_stencil_.size()};
        }
        std::array<std::size_t, 6> capacities() const {
            return {colour_.capacity(), depth_.capacity(), stencil_.capacity(), back_colour_.capacity(), back_depth_.capacity(), back_stencil_.capacity()};
        }
        float first_depth() const { return depth_.at(0); }
        std::uint8_t first_stencil() const { return stencil_.at(0); }
        void base_raster() { Device::raster(nullptr, 0); }
        const std::vector<std::uint8_t>& texture_pixels(std::uint32_t h) { return object(h)->rgba.at(0).at(0); }
    };
    Inspect cpu;
    check(cpu.owns_cpu_pixels(), "public two-argument constructor retains CPU storage by default");
    cpu.require_pixels();
    check(cpu.sizes()[0] == 7u * 5 * 4 && cpu.sizes()[1] == 7u * 5 && cpu.sizes()[2] == 7u * 5,
          "default CPU colour depth and stencil storage retain full dimensions");
    cpu.clear(7, 0xff102030u, .5f, 0x5a);
    const std::array<std::uint8_t, 4> expected{0x10, 0x20, 0x30, 0xff};
    for (unsigned pixel = 0; pixel < 7u * 5; ++pixel)
        check(std::memcmp(cpu.rgba().data() + pixel * 4, expected.data(), 4) == 0,
              "default CPU clear preserves every framebuffer pixel");
    check(cpu.first_depth() == .5f && cpu.first_stencil() == 0x5a,
          "default CPU clear preserves depth and stencil planes");
    check(cpu.debug_colour_sum() == 35u * (0x10 + 0x20 + 0x30 + 0xff) && cpu.debug_stencil_nonzero() == 35,
          "CPU debug pixel observations remain real plane observations");
    check(cpu.debug_stencil_box() == std::array<int, 4>{0, 0, 6, 4}, "CPU debug stencil bounds retain their image meaning");
    Inspect explicit_cpu(false);
    check(explicit_cpu.owns_cpu_pixels() && explicit_cpu.sizes() == cpu.sizes(),
          "explicit protected CPU policy matches public default storage");

    Inspect external(true);
    const std::array<std::size_t, 6> empty{};
    check(!external.owns_cpu_pixels() && external.sizes() == empty && external.capacities() == empty,
          "external policy owns no current or saved CPU framebuffer allocation");
    check(external.width() == 7 && external.height() == 5, "external policy preserves logical dimensions");
    const std::uint32_t viewport[]{1, 2, 3, 4, 0, 0x3f800000u};
    external.set_viewport(viewport);
    std::array<std::uint32_t, 6> observed{};
    external.get_viewport(observed.data());
    check(std::equal(observed.begin(), observed.end(), viewport), "external policy preserves viewport state without CPU pixels");
    auto rejects = [&](auto&& operation, const char* message) {
        bool rejected = false;
        try { operation(); } catch (const std::logic_error&) { rejected = true; }
        check(rejected, message);
    };
    for (bool count_only : {false, true}) {
        external.count_only = count_only;
        rejects([&] { external.require_pixels(); }, "external storage guard rejects direct CPU access");
        rejects([&] { external.clear(0xff102030u, .5f); }, "external two-argument CPU clear fails visibly even count-only");
        rejects([&] { external.clear(7, 0xff102030u, .5f, 1); }, "external D3D CPU clear fails visibly even count-only");
        rejects([&] { external.set_render_target(0, Device::BackBuffer); }, "external base target switch cannot borrow missing CPU planes");
        rejects([&] { external.set_depth_stencil_surface(Device::DepthBuffer); }, "external base depth switch rejects even unchanged target");
        rejects([&] { external.draw_indexed_primitive(4, 0, 0, 0, 0, 0); }, "external base indexed draw rejects before resource or count shortcut");
        rejects([&] { external.draw_primitive_up(4, 0, nullptr, 0); }, "external base immediate draw rejects before count or input shortcut");
        rejects([&] { external.base_raster(); }, "external base raster rejects null zero-count input before reading it");
        rejects([&] { (void)external.rgba(); }, "external pixel view never reports a false empty image");
        rejects([&] { (void)external.debug_colour_sum(); }, "external colour sum rejects rather than reporting false zero pixels");
        rejects([&] { (void)external.debug_stencil_nonzero(); }, "external stencil count rejects rather than reporting false zero pixels");
        rejects([&] { (void)external.debug_stencil_box(); }, "external stencil bounds reject rather than reporting false empty box");
        check(external.debug_shaded() == 0, "external shaded counter remains a valid zero counter");
        check(external.sizes() == empty && external.capacities() == empty,
              "rejected base operations never allocate external framebuffer storage");
    }
    external.count_only = false;
    const char* png = "or2-test-external-raster-storage.png";
    auto exists = [&] {
        if (auto* file = std::fopen(png, "rb")) { std::fclose(file); return true; }
        return false;
    };
    check(!exists(), "external PNG rejection fixture uses an unused output name");
    check(!external.write_png(png) && !exists(), "external PNG export rejects before reading pixels or creating a file");

    const auto vb = external.create_vertex_buffer(16, 0, 0, 0);
    const auto ib = external.create_index_buffer(6, 0, 101, 0);
    const std::uint32_t payload = 0x71625344u;
    auto* mapped = external.lock(vb, 4, 4, 0);
    check(vb && ib && mapped && external.buffer_size(vb) == 16 && external.buffer_size(ib) == 6,
          "external policy retains independent buffer resources and locks");
    std::memcpy(mapped, &payload, 4); external.unlock(vb);
    std::uint32_t readback{}; std::memcpy(&readback, external.lock(vb, 4, 4, 0), 4);
    check(readback == payload, "external buffer caller writes survive without CPU framebuffer ownership");
    external.set_stream_source(0, vb, 0, 4); external.set_indices(ib);
    external.release(vb); external.release(ib);
    external.set_stream_source(0, 0, 0, 0); external.set_indices(0);

    std::vector<std::uint8_t> dds(128 + 4 * 4);
    auto word = [&](unsigned offset, std::uint32_t value) { std::memcpy(dds.data() + offset, &value, 4); };
    word(0, 0x20534444u); word(4, 124); word(12, 2); word(16, 2); word(28, 1);
    word(76, 32); word(80, 0x41); word(88, 32); word(92, 0xff0000); word(96, 0xff00);
    word(100, 0xff); word(104, 0xff000000u); word(108, 0x1000);
    for (unsigned pixel = 0; pixel < 4; ++pixel) word(128 + pixel * 4, 0x80123456u);
    outrun::platform::PcTextureFileRequest request{};
    request.data = dds.data(); request.size = static_cast<unsigned>(dds.size()); request.mip_levels = 1;
    const auto uploaded = external.create_texture_from_file(request);
    check(uploaded != 0 && external.texture_pixels(uploaded) == std::vector<std::uint8_t>({
              0x12, 0x34, 0x56, 0x80, 0x12, 0x34, 0x56, 0x80,
              0x12, 0x34, 0x56, 0x80, 0x12, 0x34, 0x56, 0x80}),
          "external policy permits synthetic DDS upload and owned decoded texture pixels");
    const auto texture = external.create_texture(2, 2, 1, 0, 21, 0);
    const auto surface = external.get_surface_level(texture, 0);
    unsigned pitch = 0;
    auto* pixels = external.lock_rect(surface, pitch);
    check(texture && surface && pixels && pitch == 8, "external policy permits texture surface scratch locks");
    for (unsigned pixel = 0; pixel < 4; ++pixel) {
        const std::uint32_t color = 0xff102030u;
        std::memcpy(pixels + pixel * 4, &color, 4);
    }
    external.unlock_rect(surface);
    check(external.texture_pixels(texture).at(0) == 0x10 && external.texture_pixels(texture).at(1) == 0x20 &&
          external.texture_pixels(texture).at(2) == 0x30 && external.texture_pixels(texture).at(3) == 0xff,
          "external texture scratch unlock preserves BGRA conversion independently of framebuffer planes");
    external.release(surface); external.release(texture); external.release(uploaded);
    check(external.live_objects() == 0 && external.errors.empty(), "external metadata resource references balance without renderer errors");
    check(external.width() == 7 && external.height() == 5 && external.sizes() == empty && external.capacities() == empty,
          "external resources and uploads never allocate CPU framebuffer arrays or change logical dimensions");
}
void lazy_surface_scratch() {
    using Device = outrun::platform::PcSoftD3D9Device;
    struct ExternalInspect : Device {
        explicit ExternalInspect(bool external = true)
            : Device(2, 2, external ? RasterStorage::External : RasterStorage::Cpu) {}
        std::size_t bytes(std::uint32_t h) { return object(h)->bytes.size(); }
        std::size_t capacity(std::uint32_t h) { return object(h)->bytes.capacity(); }
        std::uint8_t* data(std::uint32_t h) { return object(h)->bytes.data(); }
        std::uint32_t refs(std::uint32_t h) { const auto* p = object(h); return p ? p->refs : 0; }
        const std::vector<std::uint8_t>& pixels(std::uint32_t t, unsigned face = 0, unsigned level = 0) {
            return object(t)->rgba.at(face).at(level);
        }
        void paint_parent(std::uint32_t t, std::uint8_t value) {
            auto& pixels = object(t)->rgba.at(0).at(0);
            std::fill(pixels.begin(), pixels.end(), value);
        }
        std::uint32_t malformed_texture(std::uint32_t width, std::uint32_t height, std::uint32_t format) {
            Object value; value.kind = 5; value.format = format;
            value.texture.faces.resize(1);
            value.texture.faces[0].push_back({width, height, {}});
            value.rgba.resize(1); value.rgba[0].resize(1);
            return store_object(std::move(value));
        }
        std::size_t cached_surfaces() const { return surfaces_.size(); }
    };
    const auto all_zero = [](const std::uint8_t* p, std::size_t n) {
        return std::all_of(p, p + n, [](std::uint8_t value) { return value == 0; });
    };
    for (const bool external : {false, true}) {
        for (const unsigned format : {21u, 22u, 23u}) {
            ExternalInspect device(external);
            const unsigned texel_bytes = format == 23 ? 2 : 4;
            const auto texture = device.create_texture(2, 2, 1, 0, format, 0);
            device.paint_parent(texture, 0x9d);
            const auto surface = device.get_surface_level(texture, 0);
            check(texture && surface && device.refs(texture) == 2 && device.refs(surface) == 1,
                  "lazy surface publication preserves parent and caller ownership");
            check(device.buffer_size(surface) == 4 * texel_bytes,
                  "unlocked surface buffer size reports logical extent");
            check(device.bytes(surface) == (external ? 0u : 4u * texel_bytes),
                  "only External parented surfaces defer scratch size");
            if (external) check(device.capacity(surface) == 0,
                                "External GetSurface retains no scratch allocation");
            const auto alias = device.get_surface_level(texture, 0);
            check(alias == surface && device.refs(surface) == 2 && device.refs(texture) == 2,
                  "aliased lazy surfaces share scratch and one parent reference");
            unsigned pitch = 0;
            auto* scratch = device.lock_rect(surface, pitch);
            check(scratch && pitch == 2 * texel_bytes && device.bytes(surface) == 4 * texel_bytes,
                  "first lock materializes full surface with format pitch");
            check(all_zero(scratch, 4 * texel_bytes),
                  "first lock preserves zero scratch semantics without parent readback");
            check(device.pixels(texture) == std::vector<std::uint8_t>(16, 0x9d),
                  "GetSurface and lock leave parent RGBA untouched");
            if (format == 23) {
                const std::uint16_t first = 0xf800u, last = 0x07e0u;
                std::memcpy(scratch, &first, 2); std::memcpy(scratch + 6, &last, 2);
            } else {
                const std::uint32_t first = 0x7f123456u, last = 0xa0abcdefu;
                std::memcpy(scratch, &first, 4); std::memcpy(scratch + 12, &last, 4);
            }
            unsigned alias_pitch = 0;
            check(device.lock_rect(alias, alias_pitch) == scratch && alias_pitch == pitch,
                  "alias relock preserves scratch pointer and partial caller writes");
            device.unlock_rect(alias);
            const std::vector<std::uint8_t> expected = format == 23
                ? std::vector<std::uint8_t>{255, 0, 0, 255, 0, 0, 0, 255, 0, 0, 0, 255, 0, 255, 0, 255}
                : std::vector<std::uint8_t>{0x12, 0x34, 0x56, std::uint8_t(format == 22 ? 255 : 0x7f),
                    0, 0, 0, std::uint8_t(format == 22 ? 255 : 0),
                    0, 0, 0, std::uint8_t(format == 22 ? 255 : 0),
                    0xab, 0xcd, 0xef, std::uint8_t(format == 22 ? 255 : 0xa0)};
            check(device.pixels(texture) == expected,
                  "partial writes convert complete zero-initialized 21/22/23 scratch to RGBA");
            check(device.lock_rect(surface, pitch) == scratch && device.buffer_size(surface) == 4 * texel_bytes,
                  "unlock and relock retain pointer and logical buffer size");
            device.release(alias); device.release(surface);
            check(device.refs(surface) == 0 && device.refs(texture) == 1,
                  "last surface release frees scratch and drops one parent reference");
            const auto replacement = device.get_surface_level(texture, 0);
            check(replacement > surface && device.refs(replacement) == 1,
                  "released surface cache creates a fresh monotonic surface");
            if (external) check(device.capacity(replacement) == 0,
                                "replacement External surface begins without scratch");
            device.unlock_rect(replacement);
            const auto& zero_pixels = device.pixels(texture);
            for (unsigned pixel = 0; pixel < 4; ++pixel) {
                check(zero_pixels[pixel * 4] == 0 && zero_pixels[pixel * 4 + 1] == 0 &&
                      zero_pixels[pixel * 4 + 2] == 0 && zero_pixels[pixel * 4 + 3] == (format == 21 ? 0 : 255),
                      "unlock without prior lock preserves historical zero-scratch conversion");
            }
            check(device.bytes(replacement) == 4 * texel_bytes,
                  "unlock without prior lock materializes scratch for conversion");
            device.release(texture); device.release(replacement);
            check(device.live_objects() == 0 && device.errors.empty(),
                  "lazy scratch formats balance resources without errors");
        }
    }

    ExternalInspect cpu(false);
    const auto rendered = cpu.create_texture(2, 2, 1, 1, 21, 0);
    const auto target = cpu.get_surface_level(rendered, 0);
    cpu.set_render_target(0, target);
    cpu.clear(1, 0xff112233u, 1.f, 0);
    cpu.set_render_target(0, Device::BackBuffer);
    check(cpu.pixels(rendered) == std::vector<std::uint8_t>({
              0x11, 0x22, 0x33, 255, 0x11, 0x22, 0x33, 255,
              0x11, 0x22, 0x33, 255, 0x11, 0x22, 0x33, 255}),
          "CPU render-target clear updates parent RGBA independently of scratch");
    unsigned pitch = 0;
    check(all_zero(cpu.lock_rect(target, pitch), 16),
          "CPU scratch lock does not read back render-target clear pixels");
    cpu.set_render_target(0, target);
    using namespace outrun::platform::d3d9;
    cpu.set_render_state(RS_ZENABLE, 0); cpu.set_render_state(RS_LIGHTING, 0);
    cpu.set_render_state(RS_CULLMODE, CULL_NONE);
    cpu.set_texture_stage_state(0, 1, 2); cpu.set_texture_stage_state(0, 2, 0);
    cpu.set_texture_stage_state(0, 4, 2); cpu.set_texture_stage_state(0, 5, 0);
    cpu.set_fvf(0x44u);
    struct PixelVertex { float x, y, z, rhw; std::uint32_t colour; };
    const PixelVertex vertices[]{{-.5f, -.5f, .5f, 1.f, 0xffff0000u},
        {3.5f, -.5f, .5f, 1.f, 0xffff0000u}, {-.5f, 3.5f, .5f, 1.f, 0xffff0000u}};
    cpu.draw_primitive_up(4, 1, vertices, sizeof(PixelVertex));
    cpu.set_render_target(0, Device::BackBuffer);
    check(cpu.pixels_shaded > 0 && cpu.pixels(rendered)[0] == 255 && cpu.pixels(rendered)[1] == 0,
          "CPU rasterization still writes parent RGBA with independent scratch");
    check(all_zero(cpu.lock_rect(target, pitch), 16), "CPU scratch never implicitly reads back rasterized pixels");
    cpu.release(target); cpu.release(rendered);
    check(cpu.live_objects() == 0 && cpu.errors.empty(), "CPU target reference control releases cleanly");

    ExternalInspect cube_device;
    const auto cube = cube_device.create_cube_texture(4, 3, 0, 21, 0);
    const auto face0 = cube_device.get_cube_map_surface(cube, 0, 1);
    const auto face4 = cube_device.get_cube_map_surface(cube, 4, 2);
    check(face0 && face4 && face0 != face4 && cube_device.refs(cube) == 3,
          "cube faces and mips own separate lazy surfaces");
    check(cube_device.buffer_size(face0) == 16 && cube_device.buffer_size(face4) == 4 &&
          cube_device.capacity(face0) == 0 && cube_device.capacity(face4) == 0,
          "cube face mip extents are logical before allocation");
    auto* face_pixels = cube_device.lock_rect(face4, pitch);
    check(face_pixels && pitch == 4 && all_zero(face_pixels, 4) && cube_device.capacity(face0) == 0,
          "locking one cube mip does not materialize another face");
    const std::uint32_t colour = 0xff2468acu; std::memcpy(face_pixels, &colour, 4);
    cube_device.unlock_rect(face4);
    check(cube_device.pixels(cube, 4, 2) == std::vector<std::uint8_t>({0x24, 0x68, 0xac, 255}) &&
          cube_device.pixels(cube, 0, 1) == std::vector<std::uint8_t>(16),
          "cube mip scratch conversion affects only its selected face and level");
    cube_device.release(cube); cube_device.release(face0); cube_device.release(face4);
    check(cube_device.live_objects() == 0, "cube lazy surfaces release their parent");

    for (const bool external : {false, true}) {
        ExternalInspect device(external);
        const auto depth = device.create_depth_stencil_surface(3, 2, 75, 0, 0, 0);
        auto* depth_pixels = device.lock_rect(depth, pitch);
        check(depth && depth_pixels && pitch == 12 && device.bytes(depth) == 24 &&
              device.buffer_size(depth) == 24 && all_zero(depth_pixels, 24),
              "standalone base depth surface remains eager in both storage policies");
        device.unlock_rect(depth); device.release(depth);
        check(device.live_objects() == 0, "standalone depth reference control releases cleanly");
    }
    struct NativeDepthMock final : ExternalInspect {
        std::uint32_t create_depth_stencil_surface(std::uint32_t w, std::uint32_t h,
                std::uint32_t format, std::uint32_t, std::uint32_t, std::uint32_t) override {
            Object value; value.kind = 6; value.width = w; value.height = h; value.format = format;
            return store_object(std::move(value));
        }
    } native_depth;
    const auto metadata_depth = native_depth.create_depth_stencil_surface(3, 2, 75, 0, 0, 0);
    const auto* empty_lock = native_depth.lock_rect(metadata_depth, pitch);
    check(empty_lock == native_depth.data(metadata_depth) && pitch == 12 &&
          native_depth.bytes(metadata_depth) == 0 && native_depth.capacity(metadata_depth) == 0 &&
          native_depth.buffer_size(metadata_depth) == 0,
          "native-style standalone metadata depth lock does not acquire CPU scratch");
    native_depth.unlock_rect(metadata_depth); native_depth.release(metadata_depth);
    check(native_depth.live_objects() == 0, "native-style metadata depth release balances");

    {
        ExternalInspect malformed;
        for (const auto dimensions : {std::array<std::uint32_t, 3>{0xffffffffu, 1u, 21u},
                                     std::array<std::uint32_t, 3>{65536u, 65536u, 21u},
                                     std::array<std::uint32_t, 3>{0xffffffffu, 0xffffffffu, 23u}}) {
            const auto texture = malformed.malformed_texture(dimensions[0], dimensions[1], dimensions[2]);
            const auto before_slots = malformed.total_objects();
            const auto before_live = malformed.live_objects();
            const auto before_cache = malformed.cached_surfaces();
            bool rejected = false;
            try { (void)malformed.get_surface_level(texture, 0); }
            catch (const std::length_error&) { rejected = true; }
            check(rejected, "overflowing surface pitch or extent fails with length_error");
            check(malformed.total_objects() == before_slots && malformed.live_objects() == before_live &&
                  malformed.cached_surfaces() == before_cache && malformed.refs(texture) == 1,
                  "invalid surface metadata is rejected before handle cache or parent-ref publication");
            malformed.release(texture);
        }
        check(malformed.live_objects() == 0 && malformed.errors.empty(), "malformed metadata fixtures leave no retained objects");
    }
}
void sparse_resources() {
    using Device=outrun::platform::PcSoftD3D9Device;
    struct Inspect final:Device {
        Inspect():Device(4,4){}
        bool alive(std::uint32_t h){return object(h)!=nullptr;}
        std::uint32_t refs(std::uint32_t h){const auto* p=object(h);return p?p->refs:0;}
        const void* address(std::uint32_t h){return object(h);}
        std::size_t retained_objects()const{std::size_t n=0;for(const auto& p:objects_)n+=bool(p);return n;}
        std::size_t retained_slot_bytes()const{return objects_.capacity()*sizeof(objects_[0]);}
    } d;
    const auto anchor=d.create_vertex_buffer(16,0,0,0);const auto* address=d.address(anchor);
    const std::uint32_t payload=0x824b50d1u;std::memcpy(d.lock(anchor,0,4,0),&payload,4);
    std::uint32_t previous=anchor;
    for(unsigned i=0;i<50000;++i){
        const auto handle=d.create_index_buffer(16,0,0,0);
        check(handle==previous+1,"sparse handles remain monotonic across50000 allocations");
        check(d.address(anchor)==address,"live object address survives handle-table growth");
        check(d.lock(handle,0,16,0)!=nullptr,"new sparse buffer is mapped");
        d.release(handle);
        check(!d.alive(handle)&&d.lock(handle,0,1,0)==nullptr&&d.buffer_size(handle)==0,"released sparse payload is unreachable");
        d.add_ref(handle);d.release(handle);
        check(!d.alive(handle),"stale AddRef and repeated release cannot revive a handle");
        previous=handle;
    }
    std::uint32_t after{};std::memcpy(&after,d.lock(anchor,0,4,0),4);
    check(after==payload,"live buffer bytes survive released-slot growth");
    check(d.total_objects()==50001&&d.live_objects()==1&&d.retained_objects()==1,"dead slots retain no Object payloads");
    check(d.retained_slot_bytes()<=d.total_objects()*sizeof(void*)*2,"handle table grows in pointer-sized slots");
    check(d.object_kinds()==" k0=50000/0/r0 k1=1/1/r50000","tombstone kind0 and released-kind diagnostics preserved");
    d.release(anchor);check(d.live_objects()==0&&d.retained_objects()==0,"last sparse payload is freed");
    check(d.released_kinds[1]==50001,"buffer releases counted exactly once");
    check(!d.alive(0)&&!d.alive(std::numeric_limits<std::uint32_t>::max()),"invalid sparse handles stay null");

    Inspect bound;
    const auto vb=bound.create_vertex_buffer(16,0,0,0);
    bound.set_stream_source(0,vb,0,4);bound.set_stream_source(0,vb,0,4);
    check(bound.refs(vb)==2,"repeated stream binding owns exactly one reference");
    bound.release(vb);check(bound.refs(vb)==1,"stream binding retains released caller buffer");
    bound.set_stream_source(0,0,0,0);check(!bound.alive(vb),"stream unbind frees final buffer reference");
    const auto ib=bound.create_index_buffer(6,0,0,0);
    bound.set_indices(ib);bound.set_indices(ib);bound.release(ib);
    check(bound.refs(ib)==1,"index binding retains one reference");bound.set_indices(0);
    check(!bound.alive(ib),"index unbind destroys released payload");
    const auto tex=bound.create_texture(2,2,1,1,21,0);
    bound.set_texture(0,tex);bound.set_texture(0,tex);bound.release(tex);
    check(bound.refs(tex)==1,"texture binding retains one reference");bound.set_texture(0,0);
    check(!bound.alive(tex),"texture unbind frees final payload");
    const outrun::platform::PcVertexElement end[]{ {outrun::platform::PcDeclEndStream,0,0,0,0,0} };
    const auto decl=bound.create_vertex_declaration(end);
    bound.set_vertex_declaration(decl);bound.set_vertex_declaration(decl);bound.release(decl);
    check(bound.refs(decl)==1,"declaration binding retains one reference");bound.set_vertex_declaration(0);
    check(!bound.alive(decl),"declaration unbind destroys payload");

    const auto parent=bound.create_texture(2,2,1,1,21,0);
    const auto surface=bound.get_surface_level(parent,0),same=bound.get_surface_level(parent,0);
    check(surface!=0&&surface==same&&bound.refs(surface)==2&&bound.refs(parent)==2,"surface identity cache holds one parent reference");
    bound.release(parent);bound.release(same);
    check(bound.refs(parent)==1&&bound.refs(surface)==1,"surface keeps released parent alive");
    bound.set_render_target(0,surface);bound.release(surface);
    check(bound.refs(surface)==1&&bound.refs(parent)==1,"bound render target retains child and parent");
    const auto acquired=bound.get_render_target(0);check(acquired==surface&&bound.refs(surface)==2,"render target query adds reference");bound.release(acquired);
    bound.set_render_target(0,Device::BackBuffer);
    check(!bound.alive(surface)&&!bound.alive(parent),"render target unbind frees released child and parent");
    const auto parent2=bound.create_texture(2,2,1,1,21,0);
    const auto stale=bound.get_surface_level(parent2,0);bound.release(stale);
    const auto replacement=bound.get_surface_level(parent2,0);
    check(replacement>stale&&!bound.alive(stale)&&bound.refs(parent2)==2,"released surface cache entry creates fresh monotonic handle");
    bound.release(replacement);bound.release(parent2);
    const auto cube=bound.create_cube_texture(2,1,1,21,0);
    const auto face0=bound.get_cube_map_surface(cube,0,0),face4=bound.get_cube_map_surface(cube,4,0);
    check(face0!=face4&&bound.refs(cube)==3,"distinct cube faces retain independent parent references");
    bound.release(cube);bound.release(face0);check(bound.refs(cube)==1,"remaining cube face keeps parent alive");bound.release(face4);
    check(!bound.alive(cube)&&!bound.alive(face0)&&!bound.alive(face4),"last cube face releases parent");
    const auto depth=bound.create_depth_stencil_surface(2,2,75,0,0,0);
    bound.set_depth_stencil_surface(depth);bound.release(depth);
    const auto depth_ref=bound.get_depth_stencil_surface();check(depth_ref==depth&&bound.refs(depth)==2,"depth query and binding retain references");bound.release(depth_ref);
    bound.set_depth_stencil_surface(Device::DepthBuffer);check(!bound.alive(depth),"depth unbind frees final payload");
    check(bound.live_objects()==0&&bound.retained_objects()==0&&bound.errors.empty(),"all synthetic resource ownership balances without device errors");
}
void clip_vertices() {
    using Device=outrun::platform::PcSoftD3D9Device;
    struct Capture final:Device {
        using V=Device::Vertex;
        std::array<V,8> vertices{};unsigned count{};
        Capture():Device(1,1){}
        void submit(const std::array<V,3>& input){count=0;triangle(input[0],input[1],input[2]);}
        void raster(const V* input,unsigned n)override{
            if(n>vertices.size())throw std::runtime_error("clipped polygon capacity");
            count=n;std::copy(input,input+n,vertices.begin());
        }
    } d;
    std::array<Capture::V,3> input{};
    for(unsigned i=0;i<3;++i){
        float values[45];for(unsigned j=0;j<45;++j)values[j]=float(int(i*45+j)-57)/32.f;
        static_assert(sizeof(values)==sizeof(Capture::V));std::memcpy(&input[i],values,sizeof values);
        input[i].pos[2]=float(i)/2;input[i].pos[3]=1;
    }
    // Every varying, including signed zero, survives unchanged at the planes.
    input[1].t[7].w=-0.f;d.submit(input);check(d.count==3,"inside triangle retains three vertices");
    for(unsigned i=0;i<3;++i)check(std::memcmp(&input[i],&d.vertices[i],sizeof(Capture::V))==0,"inside vertex payload and ordering preserved");
    for(auto& v:input)v.pos[2]=-.25f;
    d.submit(input);check(d.count==0,"triangle outside near plane rejected");
    for(auto& v:input)v.pos[2]=1.25f;
    d.submit(input);check(d.count==0,"triangle outside far plane rejected");
    input[0].pos[2]=-.5f;input[1].pos[2]=.5f;input[2].pos[2]=1.5f;
    for(auto& v:input)v.t[3].x=3+2*v.pos[2];
    d.submit(input);check(d.count==5,"both clipping planes produce five-vertex polygon");
    for(unsigned i=0;i<d.count;++i){const auto& v=d.vertices[i];
        check(v.pos[2]>=0&&v.pos[2]<=v.pos[3],"clipped vertex is inside depth volume");
        check(std::abs(v.t[3].x-(3+2*v.pos[2]))<1e-6f,"clipped varying interpolates with position");
    }
    for(auto& v:input){v.pos[2]=0;v.pos[3]=1e-6f;}
    d.submit(input);check(d.count==0,"tiny homogeneous W remains rejected");
    for(auto& v:input)v.pos[3]=std::nextafter(1e-6f,std::numeric_limits<float>::infinity());
    d.submit(input);check(d.count==3,"W above established threshold survives");
    for(auto& v:input)v.pos[3]=1;
    input[1].pos[2]=std::numeric_limits<float>::quiet_NaN();
    d.submit(input);check(d.count==0,"nonfinite depth retains clipping rejection");
}
void indexed_vertices() {
    using Device=outrun::platform::PcSoftD3D9Device;
    struct Capture final:Device {
        using V=Device::Vertex;
        std::uint32_t vb{},ib{};
        std::vector<V> captured;
        Capture():Device(1,1) {
            vb=create_vertex_buffer(65536*16u,0,0,0);
            ib=create_index_buffer(32,0,0,0);
            const outrun::platform::PcVertexElement decl[]{
                {0,0,3,0,0,0},{outrun::platform::PcDeclEndStream,0,0,0,0,0}};
            set_vertex_declaration(create_vertex_declaration(decl));
            // Recovered VS 0 transforms POSITION with c64..c67.
            Object vs;vs.kind=3;vs.program.version=0xfffe0101;
            vs.program.blobs={0};vs.program.inputs={{0,0,0}};
            set_vertex_shader(store_object(std::move(vs)));
            set_stream_source(0,vb,0,16);set_indices(ib);
            for(unsigned i=0;i<4;++i)vs_constants[64+i][i]=1;
            for(unsigned i=0;i<65536;++i)position(i,float(i%100)/128.f);
        }
        void position(unsigned i,float x) {
            const float p[]{x,.25f,.5f,1};
            std::memcpy(lock(vb,i*16,16,0),p,sizeof p);
        }
        void indices_for(std::initializer_list<std::uint16_t> values) {
            std::memcpy(lock(ib,0,values.size()*2,0),values.begin(),values.size()*2);
        }
        void raster(const V* input,unsigned n)override{captured.insert(captured.end(),input,input+n);}
        unsigned draw(unsigned type=4,int base=0,unsigned start=0,unsigned count=1) {
            captured.clear();return draw_indexed_primitive(type,base,0,65536,start,count);
        }
        void wrap_generation(){vertex_generation_=std::numeric_limits<std::uint32_t>::max();}
        void input_layout(std::uint8_t type) {
            const outrun::platform::PcVertexElement decl[]{
                {0,0,type,0,0,0},{0,16,3,0,5,7},
                {outrun::platform::PcDeclEndStream,0,0,0,0,0}};
            set_vertex_declaration(create_vertex_declaration(decl));
        }
        void route(std::vector<outrun::platform::PcShaderProgram::Input> inputs) {
            Object vs;vs.kind=3;vs.program.version=0xfffe0101;
            vs.program.blobs={0};vs.program.inputs=std::move(inputs);
            set_vertex_shader(store_object(std::move(vs)));
        }
        bool matches_reference() {
            const auto expected=captured;captured.clear();std::array<V,3> v{};
            for(unsigned k=0;k<3;++k){std::uint16_t i;
                std::memcpy(&i,object(indices)->bytes.data()+k*2,2);
                if(!shade_vertex(i,0,v[k]))return false;
            }
            triangle(v[0],v[1],v[2]);
            return captured.size()==expected.size()&&
                (captured.empty()||std::memcmp(captured.data(),expected.data(),captured.size()*sizeof(V))==0);
        }
    } d;
    d.indices_for({10,11,12});
    check(d.draw()==0&&d.captured.size()==3,"indexed triangle decoded");
    check(d.captured[0].pos[0]==10/128.f&&d.captured[2].pos[0]==12/128.f,"nonzero index origin preserves vertex order");
    const auto original=d.captured;
    d.vs_constants[64][3]=.125f;
    check(d.draw()==0&&d.captured[0].pos[0]==original[0].pos[0]+.125f,"constant changes invalidate prior draw vertices");
    d.position(10,.5f);
    check(d.draw()==0&&d.captured[0].pos[0]==.625f,"locked vertex edits appear on the next draw");
    d.position(10,10/128.f);d.vs_constants[64][3]=0;
    d.indices_for({20,21,22});
    check(d.draw(4,-10)==0&&d.captured.size()==3,"valid negative base accepted");
    check(std::memcmp(d.captured.data(),original.data(),3*sizeof(Capture::V))==0,"base changes preserve exact transformed payload");
    d.indices_for({30,31,32});
    check(d.draw()==0&&d.captured[0].pos[0]==30/128.f,"new index origin does not reuse prior cached vertices");
    d.indices_for({0,4095,1});
    check(d.draw()==0&&d.captured.size()==3&&d.captured[1].pos[0]==95/128.f,"bounded span includes its upper endpoint");
    d.indices_for({0,4096,1});
    check(d.draw()==0&&d.captured.size()==3&&d.captured[1].pos[0]==96/128.f,"sparse span preserves the middle vertex");
    d.indices_for({0,65535,1});
    check(d.draw()==0&&d.captured.size()==3&&d.captured[1].pos[0]==35/128.f,"full 16-bit index span preserves all vertices");
    d.indices_for({10,11,12});d.draw();d.wrap_generation();d.position(10,.75f);
    check(d.draw()==0&&d.captured[0].pos[0]==.75f,"generation wrap cannot reuse stale vertices");
    d.indices_for({0,1,2,3});
    check(d.draw(5,0,0,2)==0&&d.captured.size()==6,"indexed strip produces two triangles");
    check(d.captured[3].pos[0]==2/128.f&&d.captured[4].pos[0]==1/128.f,"strip keeps alternating winding");
    check(d.draw(4,0,15,1)!=0&&d.captured.empty(),"short index buffer rejected before decoding");
    check(d.draw(4,0,0,std::numeric_limits<std::uint32_t>::max())!=0&&d.captured.empty(),"list index count overflow rejected");
    check(d.draw(5,0,0,std::numeric_limits<std::uint32_t>::max())!=0&&d.captured.empty(),"strip index count overflow rejected");
    check(d.draw(4,0,std::numeric_limits<std::uint32_t>::max(),1)!=0&&d.captured.empty(),"index start overflow rejected");
    d.indices_for({10,11,12});
    // These bits also give in-volume positions when decoded as byte elements.
    for(unsigned i=10;i<=12;++i)d.position(i,.5f);
    for(std::uint8_t type=0;type<=5;++type){
        d.input_layout(type);d.route({{0,0,0}});
        check(d.draw()==0&&!d.captured.empty()&&d.matches_reference(),"vertex input route matches reference for every supported element type");
    }
    d.input_layout(3);d.route({{5,7,0}});
    check(d.draw()==0&&d.matches_reference(),"new shader routes nonzero usage index without stale mappings");
    d.route({{0,0,0},{0,0,15},{5,7,0},{5,7,15},{0,0,0}});
    check(d.draw()==0&&d.matches_reference(),"duplicate semantics and registers preserve declaration overwrite order");
    d.route({{0,0,0},{11,9,16}});
    check(d.draw()==0&&d.matches_reference(),"unmatched shader inputs do not alter the vertex route");
    d.route({{0,0,16}});
    check(d.draw()!=0&&d.captured.empty()&&!d.errors.empty(),"out-of-range matched shader register fails explicitly");
}
void scaling() {
    using namespace outrun::vita;
    const std::array<std::uint8_t,8> src{{255,0,0,255, 0,255,0,255}};
    const RgbaFrame f{src.data(),src.size(),8,2,1};
    std::array<std::uint8_t,80> dst; dst.fill(0xAB);
    check(scale_letterbox(f,dst.data(),dst.size(),20,4,4),"letterbox conversion");
    for (unsigned y=0;y<4;++y) {
        for(unsigned x=0;x<4;++x) {
            const unsigned p=y*20+x*4;
            const bool content=y==1||y==2;
            check(dst[p]==(content&&x<2?255:0),"red channel");
            check(dst[p+1]==(content&&x>=2?255:0),"green channel");
            check(dst[p+2]==0&&dst[p+3]==255,"blue/alpha");
        }
        check(dst[y*20+16]==0xAB&&dst[y*20+19]==0xAB,"row padding preserved");
    }
    const auto copy=dst;
    check(!scale_letterbox({src.data(),7,8,2,1},dst.data(),80,20,4,4),"short source rejected");
    check(dst==copy,"no changes after bad source");
    check(!scale_letterbox(f,dst.data(),75,20,4,4),"short destination rejected");
    check(dst==copy,"no changes after bad destination");
    check(!valid_frame({src.data(),8,8,0,1}),"zero width rejected");
    check(!valid_frame({src.data(),8,7,2,1}),"short pitch rejected");
    check(!valid_frame({nullptr,8,8,2,1}),"null source rejected");
    std::array<std::uint8_t,4> tiny{};
    check(scale_letterbox(f,tiny.data(),4,4,1,1),"one pixel destination");
    check(tiny[0]==255&&tiny[1]==0,"one pixel sample");
}
void pipeline() {
    using namespace outrun;
    Sink sink;
    vita::ScenePresenter p(sink,8,8);
    p.set_pc_scene([](platform::PcD3D9Device& base){
        auto& d=static_cast<platform::PcSoftD3D9Device&>(base);
        using namespace platform::d3d9;
        d.clear(0xFF000000u,1.f);
        d.set_render_state(RS_ZENABLE,0); d.set_render_state(RS_LIGHTING,0);
        d.set_render_state(RS_CULLMODE,CULL_NONE);
        d.set_texture_stage_state(0,1,2); d.set_texture_stage_state(0,2,0);
        d.set_texture_stage_state(0,4,2); d.set_texture_stage_state(0,5,0);
        d.set_fvf(0x44u);
        struct V {float x,y,z,rhw;std::uint32_t color;};
        const V v[]={{-0.5f,-0.5f,.5f,1.f,0xFFFF0000u},{7.5f,-0.5f,.5f,1.f,0xFFFF0000u},{-.5f,7.5f,.5f,1.f,0xFFFF0000u}};
        d.draw_primitive_up(4,1,v,sizeof(V));
    });
    check(p.draw(),p.error().c_str());
    check(sink.calls==1&&p.frames()==1,"one actual frame");
    const auto& cpu=dynamic_cast<platform::PcSoftD3D9Device&>(p.device());
    check(cpu.triangles_drawn>0&&cpu.pixels_shaded>0,"upstream rasterizer executed");
    check(sink.pixels[(1*8+1)*4]==255&&sink.pixels[(1*8+1)*4+1]==0,"triangle pixels");
    check(sink.pixels[(7*8+7)*4]==0,"outside triangle");
    const std::array<std::uint8_t,4> movie{{17,31,59,255}};
    check(p.set_movie_frame(movie.data(),1,1)&&p.draw(),"movie frame delivered");
    check(sink.pixels==std::vector<std::uint8_t>(movie.begin(),movie.end()),"movie bytes preserved");
    check(p.set_movie_frame(nullptr,0,0)&&p.draw(),"movie cleared");
    platform::FrontendSprites sprites;
    p.bind_sprites(sprites); p.set_frontend_visible(true);p.set_frontend_token(0x440094);
    check(!p.frontend_animation_complete(),"missing animation cannot report completion");
    auto* s=sprites.get_mutable(0);s->allocated=true;s->visible=true;s->token=0x440094;s->status=1;
    check(!p.frontend_animation_complete(),"active animation stays active");
    s->status=2;check(p.frontend_animation_complete(),"authored completion observed");
    check(p.set_frontend_overlay(s->token,1.f),"overlay owned by PC sprite");
    sink.reject=true;
    check(!p.draw()&&p.error()=="injected display failure","display failure propagated");
    sink.reject=false;check(!p.draw(),"failure stays sticky");
    vita::ScenePresenter missing(sink,8,8);
    check(!missing.draw()&&missing.error().find("callback")!=std::string::npos,"unbound scene rejected");
    vita::ScenePresenter unsupported(sink,8,8);
    check(!unsupported.set_start_loading_scene(0),"unfinished START overlay is explicit");
    vita::ScenePresenter throwing(sink,8,8);
    throwing.set_pc_scene([](platform::PcD3D9Device&){throw std::runtime_error("injected scene failure");});
    check(!throwing.draw()&&throwing.error()=="injected scene failure","scene error propagated");
}
outrun::platform::FrontendPreviewPack loading_pack() {
    using namespace outrun::platform;
    FrontendPreviewPack pack;
    // DDS rows: two red, two green. START must flip V, preserving X and RGBA.
    pack.textures.push_back({7,4,4,MeshPreviewTextureFormat::bc1,
                             {0x00,0xf8,0xe0,0x07,0x00,0x00,0x55,0x55}});
    pack.textures.push_back({9,4,4,MeshPreviewTextureFormat::bc1,
                             {0x1f,0x00,0x00,0x00,0,0,0,0}});
    FrontendPreviewDraw background;
    background.source_texture=7;background.crop={{0,0,4,4}};
    background.corners={{{0,0},{8,0},{8,8},{0,8}}};
    FrontendPreviewDraw overlay=background;
    overlay.source_texture=9;overlay.layer_order=1;
    overlay.corners={{{3,3},{5,3},{5,5},{3,5}}};
    // Reverse order deliberately: the layer order owns the result.
    pack.draws={overlay,background};
    pack.scenes={{0,8,8,0,2},{1,8,8,0,0}};
    return pack;
}
void loading() {
    using namespace outrun;
    Sink sink;
    vita::ScenePresenter p(sink,8,8);
    unsigned scenes=0;
    p.set_pc_scene([&](platform::PcD3D9Device& base){
        ++scenes;
        auto& d=static_cast<platform::PcSoftD3D9Device&>(base);
        d.clear(0xff112233u,1.f);d.set_fvf(0x44u);
    });
    check(p.load_start_loading(loading_pack()),p.error().c_str());
    check(p.set_start_loading_scene(0)&&p.set_start_loading_visible(true),"START enabled");
    check(p.draw(),p.error().c_str());
    const auto pixel=[&](unsigned x,unsigned y,unsigned r,unsigned g,unsigned b) {
        const auto i=(y*8+x)*4;
        return sink.pixels[i]==r&&sink.pixels[i+1]==g&&sink.pixels[i+2]==b&&sink.pixels[i+3]==255;
    };
    check(pixel(1,1,0,255,0),"START top is source bottom, correct green channel");
    check(pixel(1,6,255,0,0),"START bottom is source top, correct red channel");
    check(pixel(4,4,0,0,255),"START layer order, blue channel, quad coverage");
    check(scenes==1&&dynamic_cast<platform::PcSoftD3D9Device&>(p.device()).fvf()==0x44u,"START preserves game callbacks and device state");
    const std::array<std::uint8_t,4> movie{{10,20,30,255}};
    check(p.set_movie_frame(movie.data(),1,1)&&p.draw(),"START covers movie");
    check(pixel(1,1,0,255,0),"START remains topmost");
    check(p.set_start_loading_scene(1)&&p.draw(),"second START scene");
    check(pixel(4,4,0,0,0),"scene switch clears previous pixels");
    check(p.set_start_loading_visible(false)&&p.draw(),"START hidden");
    check(sink.pixels==std::vector<std::uint8_t>(movie.begin(),movie.end()),"movie restored after START");
    check(p.set_movie_frame(nullptr,0,0)&&p.draw(),"game scene restored");
    check(pixel(1,1,17,34,51),"game bytes restored after START");
    check(!p.set_start_loading_scene(2)&&!p.draw(),"invalid START index is sticky");
    vita::ScenePresenter absent(sink,8,8);
    check(absent.set_start_loading_visible(false),"missing hidden pack allowed");
    check(!absent.set_start_loading_visible(true),"missing visible pack rejected");

    vita::LoadingScene renderer(8,8);
    std::string why;
    check(renderer.load(loading_pack(),why)&&renderer.render(0,why),"standalone START loaded");
    const auto good=renderer.frame();
    const std::vector<std::uint8_t> saved(good.data,good.data+good.bytes);
    const auto reject=[&](platform::FrontendPreviewPack pack,const char* message) {
        check(!renderer.load(std::move(pack),why)&&!why.empty(),message);
        check(renderer.render(0,why),"previous pack survives a rejected replacement");
        const auto f=renderer.frame();
        check(saved==std::vector<std::uint8_t>(f.data,f.data+f.bytes),"rejection preserves previous pixels");
    };
    auto pack=loading_pack();pack.animation={1};reject(pack,"animated START rejected");
    pack=loading_pack();pack.scenes.clear();reject(pack,"empty START rejected");
    pack=loading_pack();pack.textures[0].bytes.pop_back();reject(pack,"short BC1 rejected");
    pack=loading_pack();pack.textures[1].source_index=7;reject(pack,"duplicate texture rejected");
    pack=loading_pack();pack.draws[0].source_texture=99;reject(pack,"missing texture rejected");
    pack=loading_pack();pack.draws[0].crop[2]=5;reject(pack,"outside crop rejected");
    pack=loading_pack();pack.draws[0].corners[0][0]=std::numeric_limits<float>::quiet_NaN();
    reject(pack,"NaN vertex rejected");
    pack=loading_pack();pack.scenes[0].first_draw=0xffffffffu;reject(pack,"overflow draw range rejected");
    check(!renderer.render(2,why),"standalone scene bounds checked");
    for (const auto format:{platform::MeshPreviewTextureFormat::bc2,platform::MeshPreviewTextureFormat::bc3}) {
        pack=loading_pack();auto& texture=pack.textures[0];
        texture.format=format;
        texture.bytes.insert(texture.bytes.begin(),8,format==platform::MeshPreviewTextureFormat::bc2?255:0);
        if(format==platform::MeshPreviewTextureFormat::bc3)texture.bytes[0]=255;
        check(renderer.load(std::move(pack),why)&&renderer.render(0,why),"BC2/BC3 START uploaded");
        const auto f=renderer.frame();
        check(f.data[(1*8+1)*4+1]==255&&f.data[(1*8+1)*4+3]==255,"BC2/BC3 color and alpha");
    }
}
void animated_loading() {
    using namespace outrun;
    auto pack=loading_pack();
    pack.source_texture_count=1;pack.source_scene_count=1;
    pack.textures.resize(1);pack.textures[0].source_index=0;
    pack.draws.resize(1);pack.draws[0].source_texture=0;
    pack.scenes={{0x2f0000,8,8,0,1},{0x2f0000,8,8,0,1}};
    auto& a=pack.animation;a.resize(206);
    const auto put32=[&](std::size_t at,std::uint32_t v){
        for(unsigned i=0;i<4;++i)a[at+i]=std::uint8_t(v>>(i*8));
    };
    const auto putf=[&](std::size_t at,float v){std::uint32_t bits;std::memcpy(&bits,&v,4);put32(at,bits);};
    // One scene, root component, footage, layer, crop and two X keyframes.
    put32(0,8);put32(8,1);put32(12,28);put32(16,1);put32(20,64);put32(24,(8u<<16)|8u);
    put32(28+28,1);put32(28+32,88);
    put32(64,4);put32(68,4);put32(64+12,1);put32(64+16,164);
    put32(88,2u<<16);put32(88+8,64);
    putf(88+32,100);putf(88+36,100);putf(88+44,50);put32(88+48,184);
    putf(164+12,4);putf(164+16,4);
    put32(184,2);a[188]=7;a[189]=7;
    a[198]=2;a[200]=0;a[201]=4; // frame two: X = 4.0, zero Hermite tangents
    vita::LoadingScene renderer(8,8);
    std::string why;
    check(renderer.load(pack,why),why.c_str());
    const auto pixel=[&](unsigned x,unsigned y,unsigned green) {
        const auto f=renderer.frame();const auto i=(y*8+x)*4;
        return f.data[i]==0&&f.data[i+1]==green&&f.data[i+2]==0;
    };
    check(renderer.render(0,why)&&pixel(0,0,128),"START authored opacity at frame zero");
    check(renderer.render(0,why)&&pixel(0,0,0)&&pixel(2,0,128),"START advances authored X track");
    check(renderer.render(0,why)&&pixel(2,0,0)&&pixel(4,0,128),"START final authored pose");
    check(renderer.render(0,why)&&pixel(4,0,128),"START clamps at last frame");
    check(renderer.render(1,why)&&pixel(0,0,128),"START scene switch resets animation cursor");
    pack.textures[0].source_index=1;
    check(!renderer.load(pack,why),"animation source index checked before upstream view");
    pack.textures[0].source_index=0;pack.animation[88+48]=0xff;
    check(!renderer.load(pack,why),"malformed animation track rejected");
}
void unbound_renderer_data() {
    bool rejected=false;
    try { (void)outrun::platform::pc_shader_data_u32(0x740c9cu); }
    catch(const std::runtime_error& e) { rejected=std::string(e.what()).find("not bound")!=std::string::npos; }
    check(rejected,"EXE-owned render tables reject unbound data without dereferencing null");
    rejected=false;
    try { (void)outrun::platform::pc_shader_data_u32(0xffffffffu); }
    catch(const std::out_of_range&) { rejected=true; }
    check(rejected,"renderer table lookup rejects out-of-range address");
}
void gpu_dispatch() {
    using namespace outrun;
    struct State {unsigned devices{},begins{},blits{},movies{},swaps{},cpu_present{},clears{},draws{},cpu_reads{};bool reject{};std::string device_error;} state;
    struct Gpu final:platform::PcD3D9StateDevice,vita::HardwareScene {
        State& state;
        struct Texture {unsigned width;std::vector<std::uint8_t> bytes;};
        std::map<unsigned,Texture> texels;unsigned next{};
        std::uint32_t target=0xb0000001u;
        Gpu(unsigned,unsigned,State& s):state(s){++state.devices;}
        std::string scene_error()const override{return state.device_error;}
        std::uint32_t presentation_target()const override{return 0xb0000001u;}
        vita::RgbaFrame cpu_frame()const override{++state.cpu_reads;throw std::logic_error("GPU framebuffer readback forbidden");}
        void begin_gpu_frame()override{++state.begins;}
        bool blit_gpu_frame(std::string&)override{++state.blits;return true;}
        bool blit_gpu_rgba(const vita::RgbaFrame& f,std::string& error)override{++state.movies;if(!vita::valid_frame(f)){error="invalid GPU movie";return false;}return true;}
        void finish_gpu_scene()override{}
        void clear(std::uint32_t,std::uint32_t,float,std::uint32_t)override{++state.clears;}
        void draw_primitive_up(unsigned,unsigned,const void*,unsigned)override{++state.draws;}
        std::uint32_t get_render_target(unsigned)override{return target;}
        unsigned create_texture(unsigned w,unsigned h,unsigned,unsigned,unsigned,unsigned)override{const auto id=++next;texels.emplace(id,Texture{w,std::vector<std::uint8_t>(w*h*4u)});return id;}
        unsigned get_surface_level(unsigned id,unsigned)override{return id;}
        std::uint8_t* lock_rect(unsigned id,unsigned& pitch)override{auto& t=texels.at(id);pitch=t.width*4;return t.bytes.data();}
        void unlock_rect(unsigned)override{}
        void release(unsigned)override{}
        unsigned create_vertex_buffer(unsigned,unsigned,unsigned,unsigned)override{throw std::logic_error("mock buffer creation unsupported");}
        unsigned create_index_buffer(unsigned,unsigned,unsigned,unsigned)override{throw std::logic_error("mock index creation unsupported");}
        std::uint8_t* lock(unsigned,unsigned,unsigned,unsigned)override{throw std::logic_error("mock buffer mapping unsupported");}
        void unlock(unsigned)override{throw std::logic_error("mock buffer unmapping unsupported");}
        unsigned create_vertex_declaration(const platform::PcVertexElement*)override{throw std::logic_error("mock declaration unsupported");}
        unsigned get_declaration(unsigned,platform::PcVertexElement*)override{throw std::logic_error("mock declaration query unsupported");}
        unsigned create_vertex_shader(const unsigned*)override{throw std::logic_error("mock vertex shader unsupported");}
        unsigned create_pixel_shader(const unsigned*)override{throw std::logic_error("mock pixel shader unsupported");}
        unsigned create_texture_from_file(const platform::PcTextureFileRequest&)override{throw std::logic_error("mock file texture unsupported");}
        unsigned draw_indexed_primitive(unsigned,int,unsigned,unsigned,unsigned,unsigned)override{throw std::logic_error("mock indexed draw unsupported");}
    };
    struct Output final:vita::FrameSink {
        State& state;explicit Output(State& s):state(s){}
        bool present(const vita::RgbaFrame&,std::string& error)override{++state.cpu_present;error="unwanted CPU presentation";return false;}
        bool present_accelerated(std::string& error)override{++state.swaps;if(state.reject){error="injected GPU swap failure";return false;}return true;}
    } output(state);
    vita::SceneDeviceFactory factory=[&](unsigned w,unsigned h){return std::make_unique<Gpu>(w,h,state);};
    vita::ScenePresenter p(output,8,8,factory);
    p.set_pc_scene([](platform::PcD3D9Device& d){
        d.set_fvf(0x44);
        struct V {float x,y,z,rhw;std::uint32_t colour;};
        const V triangle[]{{0,0,.5f,1,0xffffffffu},{7,0,.5f,1,0xffffffffu},{0,7,.5f,1,0xffffffffu}};
        d.draw_primitive_up(4,1,triangle,sizeof(V));
    });
    check(p.draw(),"injected GPU frame presents");
    check(state.devices==1&&state.begins==1&&state.blits==1&&state.swaps==1,"GPU frame lifecycle");
    check(dynamic_cast<platform::PcSoftD3D9Device*>(&p.device())==nullptr,"hardware command device has no software renderer base");
    check(state.cpu_present==0&&state.cpu_reads==0&&state.draws>0,"GPU dispatch never reads or presents CPU pixels");
    const std::uint8_t movie[]{11,22,33,255};
    check(p.set_movie_frame(movie,1,1)&&p.draw()&&state.movies==1,"CPU-decoded movie uses explicit GPU upload route");
    p.set_movie_frame(nullptr,0,0);
    check(p.load_start_loading(loading_pack()),"START accepts separate injected GPU device");
    check(p.set_start_loading_visible(true)&&p.draw(),"START presents via GPU path");
    check(state.devices==2&&state.clears>0&&state.cpu_present==0&&state.cpu_reads==0,"START keeps independent GPU state and uses virtual GPU clear");
    state.reject=true;check(!p.draw()&&p.error()=="injected GPU swap failure","GPU swap failure propagates");
    state.reject=false;check(!p.draw(),"GPU failure remains sticky");
    Sink cpu;
    vita::ScenePresenter incompatible(cpu,8,8,factory);
    incompatible.set_pc_scene([](platform::PcD3D9Device&){});
    check(!incompatible.draw()&&incompatible.error().find("cannot present GPU")!=std::string::npos,"CPU-only sink rejects GPU presentation explicitly");
    vita::ScenePresenter failed(output,8,8,factory);
    failed.set_pc_scene([&](platform::PcD3D9Device&){state.device_error="injected state-only backend failure";});
    check(!failed.draw()&&failed.error()==state.device_error,"state-only backend errors propagate");
    state.device_error.clear();check(!failed.draw(),"state-only backend failure remains sticky");
    vita::ScenePresenter wrong_target(output,8,8,factory);
    wrong_target.set_pc_scene([](platform::PcD3D9Device& d){dynamic_cast<Gpu&>(d).target=17;});
    check(!wrong_target.draw()&&wrong_target.error().find("backbuffer")!=std::string::npos,"state-only backend must restore its presentation target");
    bool rejected=false;
    try{vita::ScenePresenter no_status(output,8,8,[](unsigned w,unsigned h){return std::make_unique<platform::PcSoftD3D9Device>(w,h);});}
    catch(const std::runtime_error& e){rejected=std::string(e.what()).find("presentation/status")!=std::string::npos;}
    check(rejected,"a device without explicit status/presentation contract is rejected");
}
}
int main(int argc,char** argv) {
    if(argc==3&&std::string(argv[1])=="--gpu-reference") {
        try {
            auto owned=outrun::vita::make_reference_scene_device(640,480);
            auto& d=dynamic_cast<outrun::platform::PcSoftD3D9Device&>(*owned);
            const auto probes=outrun::vita::test::gpu_scene_fixture(d);
            for(const auto& error:d.errors)std::fprintf(stderr,"GPU reference renderer: %s\n",error.c_str());
            check(d.errors.empty(),"synthetic GPU fixture reference has no renderer errors");
            for(const auto& p:probes){const auto at=(std::size_t(p.y)*640+p.x)*4;
                const auto c=p.argb;const unsigned wanted[]{(c>>16)&255,(c>>8)&255,c&255};
                for(unsigned k=0;k<3;++k)check(std::abs(int(d.rgba()[at+k])-int(wanted[k]))<=1,p.label);}
            check(d.write_png(argv[2]),"write GPU fixture CPU reference");
            std::printf("Synthetic reference: %u pixel probes passed\n",unsigned(probes.size()));return 0;
        }catch(const std::exception& e){std::fprintf(stderr,"GPU reference FAIL: %s\n",e.what());return 1;}
    }
    try {external_raster_storage();lazy_surface_scratch();sparse_resources();clip_vertices();indexed_vertices();scaling();pipeline();loading();animated_loading();unbound_renderer_data();gpu_dispatch();std::printf("Vita scene pipeline: PASS; %u checks; synthetic pixels and mock GPU routing only\n",checks);return 0;}
    catch(const std::exception& e){std::fprintf(stderr,"FAIL: %s (%u checks)\n",e.what(),checks);return 1;}
}
