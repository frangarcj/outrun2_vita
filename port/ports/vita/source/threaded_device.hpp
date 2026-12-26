#pragma once
#include "platform/pc_d3d9_state.hpp"
#include "scene_device.hpp"
#include <cstdint>
#include <memory>
#include <string>

namespace outrun::vita {
// vitaGL devices behind a render thread. The game thread keeps a copy of the
// D3D9 state (every Get is answered from it) and records state changes, draws
// and frame operations; one render thread replays them, in order, on the real
// vitaGL devices, so all GL/GXM work leaves the game thread. Calls that return
// device data (creation, locks, queries, sizes) wait for the queue to drain and
// run on the render thread. Asynchronous failures are reported through
// scene_error() at the latest one frame later, never ignored.
std::unique_ptr<platform::PcD3D9StateDevice> make_threaded_vitagl_device(std::uint32_t width,std::uint32_t height);
// The same recorder over any scene device `real` creates on the render
// thread (the host checks wrap the CPU reference device with it).
// stages 2: one more thread between the game thread and the device's, which
// runs the deferred renderer work (PcD3D9Device::defer) and records its calls.
std::unique_ptr<platform::PcD3D9StateDevice> make_threaded_device(SceneDeviceFactory real,std::uint32_t width,std::uint32_t height,unsigned stages=1);
// True once a threaded device has started the render thread.
bool render_thread_active();
// Queues the buffer swap after the frame's commands; waits while the render
// thread is a whole frame behind (at most one queued frame).
bool render_thread_present(std::string& error);
// Drains the queue, finishes the vitaGL session on the render thread and
// joins it. Without a render thread it finishes the session directly.
bool finish_render_thread(std::string& error);
}
