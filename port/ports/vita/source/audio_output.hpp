#pragma once
#include "runtime/host_platform.hpp"
#include <array>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <thread>

namespace outrun::vita {
// play() must finish reading the buffer before returning. Lifecycle operations
// are owner-thread only; submit/statistics can run while the worker is playing.
struct AudioDevice {
    void* user{};
    int (*open)(void*, unsigned frames, unsigned rate){};
    int (*play)(void*, int port, const std::int16_t* stereo){};
    int (*close)(void*, int port){};
};

class QueuedAudioOutput final : public runtime::AudioOutput {
public:
    static constexpr std::size_t BlockFrames=512;
    static constexpr std::size_t CapacityFrames=8192;
    explicit QueuedAudioOutput(AudioDevice device):device_(device){}
    ~QueuedAudioOutput() override;
    QueuedAudioOutput(const QueuedAudioOutput&)=delete;
    QueuedAudioOutput& operator=(const QueuedAudioOutput&)=delete;

    bool open(std::string& error) override;
    bool submit(const std::vector<std::int16_t>& stereo, std::string& error) override;
    void close() override;
    std::uint64_t submitted_frames() const override;
    // Conservative: the active block remains counted until play() finishes.
    std::size_t queued_frames() const override;
    int last_error() const;

private:
    void worker() noexcept;
    AudioDevice device_;
    mutable std::mutex mutex_;
    std::condition_variable ready_;
    std::thread thread_;
    std::array<std::int16_t,CapacityFrames*2> queue_{};
    std::array<std::int16_t,BlockFrames*2> block_{};
    std::size_t head_{},size_{},in_flight_{};
    std::uint64_t submitted_{};
    int port_{-1},error_{};
    bool stopping_{true};
};

#ifdef __vita__
AudioDevice native_audio_device();
#endif
}
