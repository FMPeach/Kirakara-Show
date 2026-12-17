#pragma once
#include "cast_http.hpp"
#include "../audio/mixer.hpp"
#include "../../show_host/cast/mpeg_ts_muxer.h"

#include <android/native_window.h>
#include <media/NdkMediaCodec.h>
#include <array>
#include <chrono>
#include <memory>

namespace kirakara::show::android {

class Media;

// Single EGL output; no readback. Transport time does not follow song seeks.
class Cast {
public:
    ~Cast();
    bool open(uint16_t port, int width, int height);
    ANativeWindow* surface() const { return window_; }
    uint16_t port() const { return failed ? 0 : http_.port(); }
    bool due(int64_t vsyncNs);
    int64_t timestampNs() const {
        const auto pts = frame_ * 3000;
        return (pts / 90000) * 1000000000LL + (pts % 90000) * 1000000000LL / 90000;
    }
    bool submitAudio(Media* media);
    std::atomic<bool> failed{};

private:
    bool feedAudio();
    bool drain(bool video);
    bool packet(bool video, const uint8_t* bytes, size_t n, AMediaCodecBufferInfo info);
    void worker();

    CastHttp http_;
    MpegTsMuxer mux_;
    AMediaCodec *avc_{}, *aac_{};
    bool videoStarted_{}, audioStarted_{};
    ANativeWindow* window_{};
    std::vector<uint8_t> config_;
    int64_t frame_{-1}, lastVideo_{-1}, audioIn_{}, audioOut_{};
    int debt_{};
    int64_t originNs_{};
    std::atomic<int64_t> submitted_{-1};
    static constexpr size_t capacity = 16384;
    std::array<Stereo, capacity> pcm_{};
    std::atomic<uint64_t> read_{}, written_{};
    std::atomic<bool> closing_{};
    std::thread thread_;
};

} // namespace kirakara::show::android
