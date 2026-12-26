#pragma once
#include "frame_sink.hpp"
#include "runtime_clock.hpp"
#include "runtime/host_platform.hpp"
#include "hardware_scene.hpp"
#include <functional>
#include <string>

namespace outrun::vita {
struct LaunchOptions {
    std::string game_root, state_root;
    std::uint64_t max_frames{}; // zero: interactive native run
    SceneDeviceFactory device_factory{};
    bool collect_profiles{true}; // Configure once before host/audio startup.
};
struct LaunchResult {
    int code{};
    std::string phase, detail;
    std::uint64_t frames{};
};
using StatusLine = std::function<void(const std::string&)>;
LaunchResult preflight_game(const std::string& root, const StatusLine& status);
LaunchResult launch_game(const LaunchOptions&, RuntimeClock&, FrameSink&, runtime::AudioOutput&,
                         std::function<runtime::PadSnapshot()> read_pad, const StatusLine& status);
}
