#pragma once
#include "frame_sink.hpp"
#include "loading_scene.hpp"
#include "runtime/host_platform.hpp"
#include "platform/frontend_sprites.hpp"
#include <memory>

namespace outrun::vita {
// CPU reference by default; an injected hardware device replaces rasterization.
class ScenePresenter final : public runtime::Presenter {
public:
    ScenePresenter(FrameSink& sink, std::uint32_t width = 640, std::uint32_t height = 480,
                   SceneDeviceFactory factory = {});
    platform::PcD3D9StateDevice& device() { return *device_; }
    void bind_sprites(platform::FrontendSprites& sprites) { sprites_ = &sprites; }
    bool load_start_loading(platform::FrontendPreviewPack pack);
    const std::string& error() const { return error_; }
    std::uint64_t frames() const { return frames_; }
    bool set_start_loading_scene(std::uint32_t) override;
    bool set_start_loading_visible(bool) override;
    bool set_frontend_visible(bool) override;
    bool set_frontend_glyphs(const std::vector<platform::FrontendGlyph>&) override;
    bool set_frontend_images(const std::vector<platform::FrontendListImage>&) override;
    bool set_frontend_icons(const std::vector<platform::FrontendWindowIcon>&) override;
    bool set_frontend_token(std::uint32_t) override;
    bool set_frontend_overlay(std::uint32_t, float) override;
    bool set_frontend_game_backdrop(bool) override;
    bool set_movie_frame(const std::uint8_t*, std::uint32_t, std::uint32_t) override;
    bool set_pc_scene(std::function<void(platform::PcD3D9Device&)>) override;
    bool draw() override;
    bool frontend_animation_complete() const override;
    void scene_to_frame() override;
    void cycle_pc_diagnostic() override;
    void disable_pc_specialised_shaders() override;
private:
    bool fail(const std::string&);
    FrameSink& sink_;
    std::unique_ptr<platform::PcD3D9StateDevice> device_;
    LoadingScene loading_;
    std::uint32_t loading_scene_{};
    bool loading_visible_{};
    platform::FrontendSprites* sprites_{};
    std::function<void(platform::PcD3D9Device&)> scene_;
    std::vector<std::uint8_t> movie_;
    std::uint32_t movie_width_{}, movie_height_{}, frontend_token_{};
    bool frontend_visible_{};
    std::uint64_t frames_{};
    std::string error_;
};
}
