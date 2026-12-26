#include "scene_presenter.hpp"
#include <cmath>
#include <stdexcept>
#include <utility>

namespace outrun::vita {
ScenePresenter::ScenePresenter(FrameSink& sink, std::uint32_t w, std::uint32_t h, SceneDeviceFactory factory)
    : sink_(sink), loading_(w,h,factory) {
    if (!w || !h || w > 960 || h > 544) throw std::invalid_argument("Invalid software scene dimensions");
    device_ = factory?factory(w,h):make_reference_scene_device(w,h);
    if (!device_) throw std::runtime_error("Scene device creation failed");
    (void)scene_output(*device_);
}
bool ScenePresenter::fail(const std::string& text) {
    if (error_.empty()) error_ = text;
    return false;
}
bool ScenePresenter::load_start_loading(platform::FrontendPreviewPack pack) {
    if (!error_.empty()) return false;
    std::string why;
    if (!loading_.load(std::move(pack),why)) return fail(why);
    loading_scene_ = 0;
    return true;
}
bool ScenePresenter::set_start_loading_scene(std::uint32_t scene) {
    if (!error_.empty()) return false;
    if (scene >= loading_.scenes()) return fail("START scene is not available");
    loading_scene_ = scene;
    return true;
}
bool ScenePresenter::set_start_loading_visible(bool visible) {
    if (!error_.empty()) return false;
    if (visible && !loading_.scenes()) return fail("START loading pack is not available");
    loading_visible_ = visible;
    return true;
}
bool ScenePresenter::set_frontend_visible(bool visible) {
    frontend_visible_ = visible; return error_.empty();
}
// GameHost routes these lists to native_sprite2d_set_frontend before rendering
// the PC scene. Independently submitted lists would otherwise be silently lost.
bool ScenePresenter::set_frontend_glyphs(const std::vector<platform::FrontendGlyph>& v) {
    return v.empty() ? error_.empty() : fail("Submit glyphs through the bound PC 2D renderer");
}
bool ScenePresenter::set_frontend_images(const std::vector<platform::FrontendListImage>& v) {
    return v.empty() ? error_.empty() : fail("Submit images through the bound PC 2D renderer");
}
bool ScenePresenter::set_frontend_icons(const std::vector<platform::FrontendWindowIcon>& v) {
    return v.empty() ? error_.empty() : fail("Submit icons through the bound PC 2D renderer");
}
bool ScenePresenter::set_frontend_token(std::uint32_t token) {
    frontend_token_ = token; return error_.empty();
}
bool ScenePresenter::set_frontend_overlay(std::uint32_t token, float frame) {
    if (!std::isfinite(frame)) return fail("Invalid frontend animation frame");
    if (!token) return error_.empty();
    if (sprites_) for (const auto& s : sprites_->instances())
        if (s.allocated && s.visible && s.token == token) return error_.empty();
    return fail("Frontend overlay is not owned by a visible PC sprite");
}
bool ScenePresenter::set_frontend_game_backdrop(bool) {
    // The PC scene is always rendered, including the title's 3D backdrop.
    return error_.empty();
}
bool ScenePresenter::set_movie_frame(const std::uint8_t* rgba, std::uint32_t w, std::uint32_t h) {
    if (!rgba && !w && !h) { movie_.clear(); movie_width_ = movie_height_ = 0; return error_.empty(); }
    if (!rgba || !w || !h || w > 1920 || h > 1080) return fail("Invalid movie dimensions");
    movie_.assign(rgba,rgba+std::size_t(w)*h*4u);
    movie_width_ = w; movie_height_ = h; return error_.empty();
}
bool ScenePresenter::set_pc_scene(std::function<void(platform::PcD3D9Device&)> scene) {
    scene_ = std::move(scene); return error_.empty();
}
bool ScenePresenter::draw() {
    if (!error_.empty()) return false;
    try {
        if (!scene_) return fail("No PC scene callback is bound");
        auto* gpu=dynamic_cast<HardwareScene*>(device_.get());
        if (gpu) gpu->begin_gpu_frame();
        scene_(*device_);
        auto& output=scene_output(*device_);
        if (const auto error=output.scene_error();!error.empty()) return fail(error);
        // Presenting an accidentally retained cube face would hide a state error.
        const auto target = device_->get_render_target(0);
        device_->release(target);
        if (target != output.presentation_target())
            return fail("PC frame did not restore the backbuffer");
        RgbaFrame frame;
        if(!gpu)frame=output.cpu_frame();
        if (!movie_.empty()) frame = {movie_.data(),movie_.size(),std::size_t(movie_width_)*4u,movie_width_,movie_height_};
        std::string why;
        if (loading_visible_) {
            if (!loading_.render(loading_scene_,why)) return fail(why);
            frame = loading_.frame();
            if (gpu && !loading_.hardware()) return fail("START lacks a GPU device");
        }
        if (gpu) {
            auto* output=loading_visible_?loading_.hardware():gpu;
            const bool ready=!movie_.empty()&&!loading_visible_?output->blit_gpu_rgba(frame,why):output->blit_gpu_frame(why);
            if (!ready || !sink_.present_accelerated(why)) return fail(why.empty()?"GPU presentation failed":why);
        } else {
            if(!valid_frame(frame))return fail("Scene device did not supply a valid CPU frame");
            if(!sink_.present(frame,why))return fail(why.empty()?"Frame sink failed":why);
        }
        ++frames_; return true;
    } catch (const std::exception& e) { return fail(e.what()); }
}
bool ScenePresenter::frontend_animation_complete() const {
    if (!frontend_visible_ || !sprites_ || !frontend_token_) return false;
    bool found = false;
    for (const auto& s : sprites_->instances()) {
        if (!s.allocated || !s.visible || s.token != frontend_token_) continue;
        found = true;
        if (s.status == 1u) return false;
    }
    return found;
}
void ScenePresenter::scene_to_frame() {
    if (auto* gpu=dynamic_cast<HardwareScene*>(device_.get())) gpu->finish_gpu_scene();
    // One 640x480 software target: neither MSAA resolve nor target scaling is needed.
}
void ScenePresenter::cycle_pc_diagnostic() { fail("Shader diagnostic cycling is not implemented"); }
void ScenePresenter::disable_pc_specialised_shaders() {
    // This reference device has one shader execution path, not GPU specialisations.
}
}
