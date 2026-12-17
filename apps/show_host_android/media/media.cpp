#include "media.hpp"
#include <fstream>

namespace kirakara::show::android {

bool Prepared::open(host::Program request) {
    program = std::move(request);
    if (!program.video.empty()) {
        video = std::make_unique<Source>();
        if (!video->open(program.video, "video/")) return false;
    }
    auto track = [&](int i, const std::string& path) {
        if (path.empty()) return true;
        auto audio = std::make_unique<Source>();
        if (!audio->open(path, "audio/")) return false;
        tracks[i] = std::move(audio);
        return true;
    };
    if (!track(0, program.vocal) || !track(1, program.accompaniment)) return false;
    if (!tracks[0] && !tracks[1]) {
        if (!video) return false;
        track(0, program.video); // A video-only source is valid.
    }
    if (!program.lyric.empty()) {
        std::ifstream file(program.lyric, std::ios::binary);
        if (!file) return false;
        const std::string krl{std::istreambuf_iterator<char>(file), {}};
        stage = std::make_unique<Stage>();
        if (krl.empty() || !stage->load(krl)) return false;
    }
    return true;
}

bool Media::start(Prepared& source, Graphics& output) {
    stage_ = std::move(source.stage);
    const int initial = source.tracks[0] ? 0 : 1;
    auto* audio = source.tracks[initial].get();
    if (source.video) {
        video_ = std::make_unique<Video>();
        output.sample(); // discard a pending buffer from the previous decoder
        output.timestamp = -1;
        if (!video_->start(std::move(source.video), output.decoderTarget())) return false;
    }
    videoMaster_ = video_ && (source.program.clock_mode == 1 || !audio);
    const int64_t us = videoMaster_ ? video_->durationUs : audio->durationUs;
    duration_ = us * .000001;
    if (audio) {
        // The selected master fixes the timeline. A split video uses program silence
        // up to its own end, even after the final source PCM buffer.
        const auto end = us > 0 ? std::llround(duration_ * sampleRate) : INT64_MAX;
        audio_ = std::make_unique<Audio>(std::move(source.tracks), initial, end, videoMaster_);
    }
    loading_ = Clock::now();
    return true;
}

void Media::pause() {
    loading_ = Clock::now();
    if (audio_) audio_->running(false);
    playing_ = started_ = false;
}

void Media::seek(double seconds) {
    if (audio_) {
        audio_->running(false);
        audio_->seek(std::llround(seconds * sampleRate));
    }
    failed_ = video_ && !video_->seek(std::llround(seconds * 1000000));
    loading_ = Clock::now();
    position_ = seconds;
    ready_ = started_ = ended_ = false;
}

bool Media::advance(Graphics& output) {
    const auto now = Clock::now();
    const auto clock = audio_ ? audio_->clock() : AudioClock{};
    if (failed_ || clock.failed) {
        failed_ = true;
        pause();
        return false;
    }
    if (playing_ && started_) {
        if (audio_) {
            position_ = std::max(position_, double(clock.frames) / sampleRate);
            ended_ = clock.ended;
        } else {
            position_ = resumeAt_ + std::chrono::duration<double>(now - anchor_).count();
            ended_ = duration_ > 0 && position_ >= duration_;
        }
    }
    if (video_) {
        const bool newFrame = output.sample();
        if (newFrame && video_->displayedUs >= 0 && output.timestamp == video_->displayedUs * 1000)
            ready_ = true;
        if (ready_ || video_->displayedUs < 0) {
            video_->advance(std::llround(position_ * 1000000), !ready_);
        }
        if (video_->failed || (video_->ended && video_->displayedUs < 0)) failed_ = true;
        if (waiting() && started_) {
            if (audio_) audio_->running(false);
            started_ = false;
        }
        if (videoMaster_ && duration_ <= 0 && video_->ended && ready_)
            ended_ = position_ >= video_->displayedUs * .000001;
    } else {
        ready_ = true;
    }
    if (waiting()) loading_ = now;
    if (!started_ && (!ready_ || (playing_ && audio_ && !clock.ready)) && now - loading_ > std::chrono::seconds(10))
        failed_ = true;
    if (failed_) {
        pause();
        return false;
    }
    if (ended_ && duration_ > 0) position_ = duration_;
    return ready_;
}

bool Media::draw(Graphics& output, double offset) {
    auto* canvas = video_ ? output.begin(video_->width, video_->height, video_->rotation)
                          : output.begin(0, 0, 0);
    if (!canvas) return false;
    return !stage_ || stage_->draw(canvas, output.width(), output.height(),
        std::max(0., position_ + offset));
}

void Media::presented() {
    if (!playing_ || started_ || !ready_ || ended_ || waiting() || (audio_ && !audio_->clock().ready)) return;
    if (audio_) audio_->running(true);
    anchor_ = Clock::now();
    resumeAt_ = position_;
    started_ = true;
}

} // namespace kirakara::show::android
