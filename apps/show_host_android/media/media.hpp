#pragma once

#include "../../show_host_shared/overlay/hud_renderer.hpp"
#include "../../show_host_shared/playback.hpp"
#include "../audio/audio.hpp"
#include "../stage/graphics.hpp"
#include "../stage/stage.hpp"
#include "cast_decode_health.hpp"
#include "video.hpp"
#include <chrono>
#include <future>
#include <memory>

namespace kirakara::show::android {

struct Prepared {
    host::Program program;
    std::unique_ptr<Source> video;
    AudioSources tracks;
    std::unique_ptr<Stage> stage;
    std::unique_ptr<Audio> audio;
    unsigned available{};
    int64_t durationUs{};
    bool videoMaster{};
    bool open(host::Program request, const skia::FontCollection& fonts);
    void primeAudio();
};

// Owned exclusively by the render loop. Shared Playback owns user commands and generations.
class Media {
public:
    bool start(Prepared& source, Graphics& output, bool casting);
    void play() { if (!playing_) loading_ = Clock::now(); playing_ = true; }
    void pause();
    void seek(double seconds);
    void set_volume(int value) { if (audio_) audio_->volume(value); }
    void set_key(int value) { if (audio_) audio_->key(value); }
    bool track(int index) { return audio_ && audio_->track(index); }
    bool ended() const { return ended_; }
    bool failed() const { return failed_; }
    double duration() const { return duration_; }
    double position() const { return position_; }
    bool ready() const { return ready_; }
    bool waiting() const { return video_ && waiting_; }
    bool advance(Graphics& output);
    bool draw(Graphics& output, double offset, const host::HudLayers* hud);
    void setCasting(bool active);
    void pullCast(Stereo* out, int count) {
        if (audio_ && started_ && playing_ && !ended_) audio_->pullCast(out, count);
    }
    void presented();

private:
    using Clock = std::chrono::steady_clock;
    std::unique_ptr<Audio> audio_;
    std::unique_ptr<Video> video_;
    std::unique_ptr<Stage> stage_;
    double position_{}, duration_{}, resumeAt_{};
    bool casting_{}, waiting_{true};
    bool playing_{}, ready_{}, started_{}, ended_{}, failed_{}, videoMaster_{};
    host::NetworkRefill refill_;
    Clock::time_point anchor_{}, loading_{}, nextCacheCheck_{};
    CastDecodeHealth decodeHealth_;
    // Destroyed before video_: a song change joins any outstanding handoff.
    std::future<bool> restart_;
};

} // namespace kirakara::show::android
