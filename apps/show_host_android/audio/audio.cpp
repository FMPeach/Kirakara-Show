#include "audio.hpp"
#include <android/log.h>
#include <algorithm>
#include <chrono>
#include <cinttypes>
#include <ctime>

namespace kirakara::show::android {
using namespace std::chrono_literals;

Audio::Audio(AudioSources sources, int track, int64_t frames, bool videoMaster)
    : selected_(track), limit_(frames), videoMaster_(videoMaster),
      available_{!!sources[0], !!sources[1]}, mixer_(std::move(sources)),
      thread_([this] { worker(); }) {}

Audio::~Audio() {
    closing_ = true;
    wake_.notify_one();
    thread_.join();
    if (castPcm_.requested > castPcm_.received) {
        __android_log_print(ANDROID_LOG_WARN, "KirakaraCast",
            "PCM underrun (song): requested=%" PRId64 " received=%" PRId64 " missing=%" PRId64,
            castPcm_.requested, castPcm_.received, castPcm_.requested - castPcm_.received);
    }
}

AudioClock Audio::clock() const {
    if (applied_ != requested_.load()) return {originRequest_, false, false, failed_, false};
    return {position_, primed_, ended_, failed_, measured_};
}

void Audio::running(bool run) {
    if (running_.exchange(run) != run) wake_.notify_one();
}

void Audio::setCasting(bool active) {
    if (wantCast_.exchange(active) != active) seek(clock().frames);
}

// Called on the same thread as seek / route changes. The worker hands off
// the single consumer token only after the AAudio callback has retired.
void Audio::pullCast(Stereo* out, int n) {
    if (!wantCast_ || !cast_ || !running_ || applied_ != requested_ || !primed_) return;
    const float gain = volume_ * .01f;
    const auto count = ring_.copy(out, n, gain);
    position_ = origin_ + ring_.consumed() + count;
    ring_.consume(count);
    const bool atEnd = drained_ && ring_.consumed() == ring_.produced();
    if (atEnd) ended_ = true;
    castPcm_.record(n, count, gain == 0, atEnd || position_ >= limit_);
    wake_.notify_one();
}

void Audio::seek(int64_t frame) {
    originRequest_ = frame;
    ++requested_;
    wake_.notify_one();
}

bool Audio::track(int index) {
    if (index < 0 || index > 1 || !available_[index]) return false;
    selected_ = index;
    return true;
}

aaudio_data_callback_result_t Audio::callback(AAudioStream*, void* ctx, void* buffer, int32_t frames) {
    auto& a = *static_cast<Audio*>(ctx);
    auto* out = static_cast<Stereo*>(buffer);
    const float gain = a.volume_.load(std::memory_order_relaxed) * .01f;
    const int count = a.ring_.copy(out, frames, gain);
#ifdef KIRAKARA_SILENT_TEST
    // Hardware scheduling remains real even when the user changes App volume during tests.
    std::fill_n(out, frames, Stereo{});
#endif
    if (count < frames && !a.drained_.load(std::memory_order_relaxed)) ++a.underruns_;
    if (count > 0) a.lastDeviceFrame_.store(a.deviceFrame_ + count, std::memory_order_relaxed);
    a.deviceFrame_ += frames;
    a.ring_.consume(count);
    return AAUDIO_CALLBACK_RESULT_CONTINUE;
}

void Audio::error(AAudioStream*, void* ctx, aaudio_result_t) {
    static_cast<Audio*>(ctx)->disconnected_ = true;
}

bool Audio::openDevice() {
    AAudioStreamBuilder* builder{};
    if (AAudio_createStreamBuilder(&builder) != AAUDIO_OK) return false;
    AAudioStreamBuilder_setDirection(builder, AAUDIO_DIRECTION_OUTPUT);
    AAudioStreamBuilder_setUsage(builder, AAUDIO_USAGE_MEDIA);
    AAudioStreamBuilder_setContentType(builder, AAUDIO_CONTENT_TYPE_MUSIC);
    AAudioStreamBuilder_setChannelCount(builder, 2);
    AAudioStreamBuilder_setSampleRate(builder, sampleRate);
    AAudioStreamBuilder_setFormat(builder, AAUDIO_FORMAT_PCM_FLOAT);
    AAudioStreamBuilder_setPerformanceMode(builder, AAUDIO_PERFORMANCE_MODE_LOW_LATENCY);
    AAudioStreamBuilder_setDataCallback(builder, callback, this);
    AAudioStreamBuilder_setErrorCallback(builder, error, this);
    const auto result = AAudioStreamBuilder_openStream(builder, &stream_);
    AAudioStreamBuilder_delete(builder);
    if (result != AAUDIO_OK) return false;
    AAudioStream_setBufferSizeInFrames(stream_, 3 * AAudioStream_getFramesPerBurst(stream_));
    return true;
}

void Audio::closeDevice() {
    if (!stream_) return;
    AAudioStream_requestStop(stream_);
    AAudioStream_close(stream_);
    stream_ = nullptr;
}

void Audio::reset(int64_t origin) {
    origin_ = origin;
    position_ = origin;
    ring_.reset();
    deviceFrame_ = lastDeviceFrame_ = 0;
    primed_ = ended_ = drained_ = disconnected_ = measured_ = false;
}

void Audio::measure() {
    const auto consumed = ring_.consumed();
    int64_t device{}, timestamp{};
    if (AAudioStream_getTimestamp(stream_, CLOCK_MONOTONIC, &device, &timestamp) == AAUDIO_OK) {
        timespec now{};
        clock_gettime(CLOCK_MONOTONIC, &now);
        const int64_t age = now.tv_sec * 1000000000LL + now.tv_nsec - timestamp;
        device += std::clamp<int64_t>(age, -100000000, 100000000) * sampleRate / 1000000000;
        measured_ = true;
    } else {
        // During startup getFramesRead can jump ahead by an entire device
        // buffer before the first presentation timestamp becomes available.
        if (!measured_ && std::chrono::steady_clock::now() - startedAt_ < 500ms) return;
        device = AAudioStream_getFramesRead(stream_);
        measured_ = false;
    }
    // Underrun silence occupies device frames, never a position in the program.
    const int64_t queued = std::max<int64_t>(0, lastDeviceFrame_ - device);
    position_ = std::max(position_.load(), origin_ + consumed - queued);
    if (drained_ && position_ >= origin_ + ring_.produced()) ended_ = true;
}

bool Audio::fill() {
    const auto written = ring_.produced();
    const auto remaining = limit_ - origin_ - written;
    const int n = static_cast<int>(std::clamp<int64_t>(remaining, 0, blockFrames));
    if (n) {
        if (!mixer_.read(ring_.writeBlock(), n, origin_ + written, selected_, key_)) return false;
        if (!videoMaster_ && mixer_.audioEnd() >= 0)
            limit_ = std::min(limit_.load(), mixer_.audioEnd());
        ring_.publish(static_cast<int>(std::clamp<int64_t>(limit_ - origin_ - written, 0, n)));
    }
    if (origin_ + ring_.produced() >= limit_) {
        drained_ = true;
        if (!ring_.produced()) ended_ = true;
    }
    if (ring_.primed() || drained_) primed_ = true;
    return true;
}

void Audio::worker() {
    bool started = false;
    unsigned retries = 0;
    while (!closing_) {
        const auto epoch = requested_.load();
        if (epoch != applied_ || disconnected_) {
            if (epoch == applied_ && ++retries > 3) { failed_ = true; break; }
            closeDevice();
            reset(epoch != applied_ ? originRequest_.load() : position_.load());
            started = false;
            cast_ = wantCast_.load();
            applied_ = epoch;
        }
        const bool streaming = cast_;
        if (started && (!running_ || ended_)) {
            // Some routes discard hundreds of ms of submitted audio on pause.
            // Resume those from the last presentation point, not the write head.
            if (!ended_ && origin_ + ring_.consumed() - position_ > sampleRate / 10) {
                closeDevice();
                reset(position_);
            } else if (AAudioStream_requestPause(stream_) != AAUDIO_OK) {
                disconnected_ = true;
            }
            started = false;
        }
        if (started) measure();
        if (!streaming && !started && primed_ && running_ && !ended_) {
            if (!stream_ && !openDevice()) { failed_ = true; break; }
            if (AAudioStream_requestStart(stream_) != AAUDIO_OK) {
                disconnected_ = true;
                continue;
            }
            started = true;
            startedAt_ = std::chrono::steady_clock::now();
        }
        if (!drained_ && ring_.canFill(streaming)) {
            if (!fill()) { failed_ = true; break; }
            continue;
        }
        std::unique_lock lock(mutex_);
        wake_.wait_for(lock, started ? 5ms : streaming ? 30ms : 100ms, [&] {
            return closing_ || requested_ != epoch || disconnected_ ||
                (!drained_ && ring_.canFill(streaming)) ||
                (!streaming && started != (running_ && !ended_));
        });
    }
    closeDevice();
}

} // namespace kirakara::show::android
