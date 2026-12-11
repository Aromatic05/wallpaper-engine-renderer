#pragma once

#include <cstdint>
#include <functional>
#include <memory>

namespace wallpaper::audio
{

class MacAudioLoopback {
public:
    using SampleCallback = std::function<void(const float* interleaved_samples,
                                              uint32_t     frame_count,
                                              uint32_t     channels,
                                              uint32_t     sample_rate)>;

    MacAudioLoopback();
    ~MacAudioLoopback();

    MacAudioLoopback(const MacAudioLoopback&)            = delete;
    MacAudioLoopback& operator=(const MacAudioLoopback&) = delete;

    bool Start(SampleCallback callback);
    void Stop();

private:
    struct Impl;
    std::shared_ptr<Impl> m_impl;
};

} // namespace wallpaper::audio
