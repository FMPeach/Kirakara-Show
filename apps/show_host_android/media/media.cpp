#include "media.hpp"
#include <android/log.h>
#include <fstream>

namespace kirakara::show::android {

bool Prepared::open(host::Program request, const skia::FontCollection& fonts) {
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
        if (krl.empty() || !stage->load(krl, fonts)) return false;
    }
    return true;
}

void Prepared::primeAudio() {
    available = (tracks[0] ? 1u : 0u) | (tracks[1] ? 2u : 0u);
    const int initial = tracks[0] ? 0 : 1;
    videoMaster = video && (program.clock_mode == 1 || !available);
    durationUs = videoMaster ? video->durationUs : tracks[initial]->durationUs;
    if (!available) return;
    const auto end = durationUs > 0 ? std::llround(durationUs * .000001 * sampleRate) : INT64_MAX;
    // Preload uses the local 120 ms target until this song takes over Cast.
    audio = std::make_unique<Audio>(std::move(tracks), initial, end, videoMaster);
}

bool Media::start(Prepared& source, Graphics& output, bool casting) {
    stage_ = std::move(source.stage);
    if (source.video) {
        video_ = std::make_unique<Video>();
        output.sample(); // discard a pending buffer from the previous decoder
        output.timestamp = -1;
        if (!video_->start(std::move(source.video), output.decoderTarget(), casting)) return false;
    }
    videoMaster_ = source.videoMaster;
    duration_ = source.durationUs * .000001;
    audio_ = std::move(source.audio);
    casting_ = casting;
    if (casting_ && audio_) audio_->setCasting(true);
    loading_ = Clock::now();
    return true;
}

void Media::pause() {
    decodeHealth_ = {};
    if (video_ && !restart_.valid()) video_->reduceInput(false);
    refill_.cancel();
    loading_ = Clock::now();
    if (audio_) audio_->running(false);
    // A covered Cast resume only needs low water. Stage preserves an
    // interrupted refill through a user pause.
    if (casting_ && playing_) waiting_ = false;
    playing_ = started_ = false;
}

void Media::setCasting(bool active) {
    if (casting_ == active) return;
    decodeHealth_ = {};
    if (video_ && !restart_.valid()) {
        video_->reduceInput(false);
        if (active) video_->requestCastRate();
    }
    refill_ = {};
    casting_ = active;
    if (audio_) {
        audio_->running(false);
        audio_->setCasting(active);
    }
    started_ = false;
    waiting_ = true;
    loading_ = Clock::now();
}

void Media::seek(double seconds) {
    if (restart_.valid()) restart_.wait();
    restart_ = {};
    decodeHealth_ = {};
    if (video_) video_->reduceInput(false);
    refill_ = {};
    if (audio_) {
        audio_->running(false);
        audio_->seek(std::llround(seconds * sampleRate));
    }
    failed_ = video_ && !video_->seek(std::llround(seconds * 1000000));
    loading_ = Clock::now();
    position_ = seconds;
    waiting_ = true;
    ready_ = started_ = ended_ = false;
}

bool Media::advance(Graphics& output) {
    const auto now = Clock::now();
    if (restart_.valid()) {
        // Keep rendering the last latched texture with live HUD and silent
        // transport audio. Only the worker may touch the decoder until get().
        if (restart_.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return ready_;
        failed_ = !restart_.get();
        __android_log_print(failed_ ? ANDROID_LOG_ERROR : ANDROID_LOG_INFO, "KirakaraCast",
            "Video decoder restart %s at %.3fs", failed_ ? "failed" : "completed", position_);
        waiting_ = true;
        loading_ = now;
    }
    const auto clock = audio_ ? audio_->clock() : AudioClock{};
    if (failed_ || clock.failed) {
        failed_ = true;
        pause();
        return false;
    }
    auto candidate = position_;
    if (playing_ && started_) {
        if (audio_) {
            candidate = std::max(position_, double(clock.frames) / sampleRate);
            ended_ = clock.ended;
        } else {
            candidate = resumeAt_ + std::chrono::duration<double>(now - anchor_).count();
            ended_ = duration_ > 0 && candidate >= duration_;
        }
    }
    if (video_) {
        // A frame notification can straddle a flush. Only acknowledge the
        // texture submitted by this decoder before selecting another picture.
        // Cast can outlive the Android UI looper's frame notification. Try
        // the submitted buffer on our next existing tick, without polling
        // when the texture is already current.
        const bool pending = video_->displayedUs >= 0 &&
            (casting_ || (!ready_ && output.timestamp >= 0)) &&
            output.timestamp != video_->displayedUs * 1000;
        const bool frozen = casting_ && !playing_ && ready_;
        if (!frozen && video_->displayedUs >= 0 && output.sample(pending) &&
                output.timestamp == video_->displayedUs * 1000)
            ready_ = true;

        const auto nextUs = std::llround(candidate * 1'000'000);
        const auto phase = started_ ? VideoPhase::playing
            : waiting_ ? VideoPhase::priming : VideoPhase::resuming;
        const auto ahead = casting_ ? LookAhead::cast
            : phase == VideoPhase::priming ? LookAhead::stage : LookAhead::next;
        const auto buffer = video_->prepare(nextUs, ahead);
        if (playing_ && !ended_) {
            bool complete = false;
            if (refill_.pending() && now >= nextCacheCheck_) {
                complete = video_->cacheComplete();
                nextCacheCheck_ = now + std::chrono::milliseconds(100);
            }
            const auto decision = buffer.playback(nextUs, video_->durationUs, phase, casting_,
                refill_, std::chrono::duration<double>(now.time_since_epoch()).count(), complete,
                decodeHealth_.probing() && video_->hasReduced());
            waiting_ = decision.wait;
            if (!decision.acceptPosition) candidate = position_;
        }
        const auto previous = video_->displayedUs;
        if (ready_ || previous < 0)
            video_->present(std::llround(candidate * 1'000'000), previous < 0, frozen);
        if (video_->failed || (video_->ended && video_->displayedUs < 0)) failed_ = true;
        if (waiting_ && started_ && !ended_) {
            // AAudio has already presented the last callback. Keep its cursor
            // and queued PCM: seek() would close and reopen the audio device.
            if (audio_) audio_->running(false);
            started_ = false;
            loading_ = now;
        }
        if (videoMaster_ && duration_ <= 0 && video_->ended && ready_)
            ended_ = candidate >= video_->displayedUs * .000001;
        if (buffer.waitingForBytes || previous != video_->displayedUs) loading_ = now;
        if (casting_ && playing_ && ready_ && !ended_ && !failed_) {
            const auto nowUs = std::chrono::duration_cast<std::chrono::microseconds>(
                now.time_since_epoch()).count();
            const bool restart = decodeHealth_.observe(nowUs, nextUs, video_->durationUs,
                buffer, phase == VideoPhase::playing && waiting_,
                phase == VideoPhase::priming && waiting_);
            video_->reduceInput(decodeHealth_.reduce(nowUs));
            if (restart && video_->canRestart()) {
                // Already at an underflow: the audio cursor is stopped. Use
                // that exact position, not a seek of the whole program.
                __android_log_print(ANDROID_LOG_WARN, "KirakaraCast",
                    "Video decoder %s at %.3fs, queue=%d limited=%d",
                    phase == VideoPhase::playing ? "slow" : "stalled",
                    candidate, buffer.frames, int(buffer.outputLimited));
                decodeHealth_.beginRecovery();
                try {
                    restart_ = std::async(std::launch::async, &Video::restartAt, video_.get(),
                        output.decoderTarget(), std::llround(candidate * 1'000'000));
                } catch (const std::system_error&) {
                    // No worker slot: keep the original decoder.
                    __android_log_print(ANDROID_LOG_WARN, "KirakaraCast", "Restart worker unavailable");
                }
            }
        }
    } else {
        ready_ = true;
    }
    position_ = candidate;
    if (!started_ && (!ready_ || (playing_ && (waiting() || (audio_ && !clock.ready)))) &&
            now - loading_ > std::chrono::seconds(10))
        failed_ = true;
    if (failed_) {
        pause();
        return false;
    }
    if (ended_ && duration_ > 0) position_ = duration_;
    return ready_;
}

bool Media::draw(Graphics& output, double offset, const host::HudLayers* hud) {
    auto* canvas = video_ ? output.begin(video_->width, video_->height, video_->rotation)
                          : output.begin(0, 0, 0);
    if (!canvas) return false;
    if (hud && !host::draw_hud_below_program(canvas, *hud)) return false;
    if (stage_ && !stage_->draw(canvas, output.width(), output.height(),
            std::max(0., position_ + offset))) return false;
    return !hud || host::draw_hud_above_program(canvas, *hud);
}

void Media::presented() {
    if (!playing_ || started_ || !ready_ || ended_ || waiting() || restart_.valid() ||
            (audio_ && !audio_->clock().ready)) return;
    if (audio_) audio_->running(true);
    anchor_ = Clock::now();
    resumeAt_ = position_;
    started_ = true;
}

} // namespace kirakara::show::android
