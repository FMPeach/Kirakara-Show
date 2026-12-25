#pragma once
#include "cast_http.hpp"
#include "cast_timing.hpp"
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
    explicit Cast(CastProfile profile) : profile_(profile), timing_(profile.fps) {}
    ~Cast();
    bool open(uint16_t port);
    ANativeWindow* surface() const { return window_; }
    uint16_t port() const { return failed ? 0 : http_.port(); }
    int64_t nextDeadlineNs() const { return timing_.nextDeadlineNs(); }
    bool due(int64_t nowNs) { return timing_.due(nowNs); }
    int64_t timestampNs() const { return timing_.timestampNs(); }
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
    const CastProfile profile_;
    CastTiming timing_;
    int64_t lastVideo_{-1}, audioIn_{}, audioOut_{};
    std::atomic<int64_t> submittedPts_{-1};
    static constexpr size_t capacity = 16384;
    std::array<Stereo, capacity> pcm_{};
    std::atomic<uint64_t> read_{}, written_{};
    std::atomic<bool> closing_{};
    std::thread thread_;
};

} // namespace kirakara::show::android
