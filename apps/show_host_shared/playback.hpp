#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <memory>
#include <string>

namespace kirakara::show::host {

struct Program {
    std::string video;
    std::string lyric;
    std::string vocal;
    std::string accompaniment;
    int clock_mode{};

    bool operator==(const Program&) const = default;
};

enum class State { idle, playing, paused, stopped };

template<class Media>
class Playback {
public:
    std::shared_ptr<Media> media;
    State state{State::idle};
    std::uint64_t generation{};
    std::uint64_t instance{};
    std::uint64_t discontinuity{};
    double offset{};

    void replace(std::shared_ptr<Media> next) {
        if (media) media->pause();
        media = std::move(next);
        media->set_volume(volume_);
        media->set_key(key_);
        state = State::paused;
        ++instance;
        ++discontinuity;
    }

    void stop() {
        ++generation;
        if (media) media->pause();
        media.reset();
        state = State::stopped;
    }

    void play() {
        if (!media) return;
        if (state == State::stopped || media->ended()) seek(0);
        media->play();
        state = State::playing;
    }

    void pause() {
        if (!media) return;
        media->pause();
        state = State::paused;
    }

    void seek(double seconds) {
        if (!media || !std::isfinite(seconds)) return;
        const auto duration = media->duration();
        seconds = std::max(0.0, seconds);
        media->seek(duration > 0 ? std::min(seconds, duration) : seconds);
        if (state == State::stopped) state = State::paused;
        ++discontinuity;
    }

    void replay() {
        if (!media) return;
        ++instance;
        seek(0);
        play();
    }

    void set_volume(int value) {
        volume_ = std::clamp(value, 0, 100);
        if (media) media->set_volume(volume_);
    }

    void set_key(int value) {
        key_ = std::clamp(value, -6, 6);
        if (media) media->set_key(key_);
    }

    void set_offset(double value) {
        offset = std::isfinite(value) ? std::clamp(value, -2.0, 2.0) : 0.0;
        ++discontinuity;
    }

    State current_state() {
        if (media && state == State::playing && media->ended()) {
            media->pause();
            state = State::stopped;
        }
        return state;
    }

private:
    int volume_{72};
    int key_{};
};

}
