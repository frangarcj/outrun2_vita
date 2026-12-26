#pragma once
#include "frame_sink.hpp"
#include "platform/frontend_preview_pack.hpp"
#include "hardware_scene.hpp"
#include <map>
#include <memory>

namespace outrun::vita {
// Separate device: drawing START cannot disturb the game's D3D9 state/resources.
class LoadingScene {
public:
    LoadingScene(std::uint32_t width, std::uint32_t height, SceneDeviceFactory factory = {});
    bool load(platform::FrontendPreviewPack pack, std::string& error);
    bool render(std::uint32_t scene, std::string& error);
    std::size_t scenes() const { return pack_.scenes.size(); }
    RgbaFrame frame() const;
    HardwareScene* hardware() const { return dynamic_cast<HardwareScene*>(device_.get()); }
private:
    std::uint32_t width_, height_;
    SceneDeviceFactory factory_;
    platform::FrontendPreviewPack pack_;
    platform::GameUiPack animation_;
    std::uint32_t current_scene_{UINT32_MAX};
    float cursor_{};
    std::unique_ptr<platform::PcD3D9StateDevice> device_;
    struct Texture { std::uint32_t handle, width, height; };
    std::map<std::uint32_t,Texture> textures_;
};
}
