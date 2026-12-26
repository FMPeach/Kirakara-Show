#pragma once

#include <algorithm>
#include <cstdint>

namespace kirakara::show::android {

struct CastProfile {
    int width, height, fps, bitrate;
};

inline constexpr CastProfile castProfiles[]{
    {1920, 1080, 60, 9'000'000},
    {1280,  720, 60, 5'500'000},
    {1920, 1080, 30, 6'500'000},
    {1280,  720, 30, 4'000'000},
};

// A single transport timeline for the whole connection, including song
// changes, silence and idle pictures. Both rates divide 48 kHz and 90 kHz.
class CastTiming {
public:
    static constexpr int maxCatchUpMs = 200;

    explicit CastTiming(int fps) : fps_(fps) {}

    // Next encoder slot on the same monotonic timeline as PCM and PTS.
    // The first frame is immediate; late wakes don't shift every later slot.
    int64_t nextDeadlineNs() const {
        return frame_ < 0 ? 0 : originNs_ + frameTimeNs(frame_ + 1);
    }

    bool due(int64_t nowNs) {
        if (frame_ < 0) originNs_ = nowNs;
        const auto next = (nowNs - originNs_ + 1'000'000) * fps_ / 1'000'000'000;
        if (next <= frame_) return false;
        // Skip late pictures but cover the missed PCM, up to 200 ms after sleep.
        debt_ = static_cast<int>(std::min<int64_t>(next - frame_, fps_ * maxCatchUpMs / 1000));
        frame_ += debt_;
        if (frame_ != next) originNs_ = nowNs - timestampNs();
        return true;
    }

    int pcmFrames(int sampleRate) const { return debt_ * (sampleRate / fps_); }
    int64_t timestampNs() const { return frameTimeNs(frame_); }
    int64_t pts() const { return frame_ * (90'000 / fps_); }

    // MediaCodec returns the EGL timestamp in whole microseconds.
    int64_t encodedPts(int64_t us) const {
        return (us * fps_ + 500'000) / 1'000'000 * (90'000 / fps_);
    }

private:
    int64_t frameTimeNs(int64_t index) const {
        return index / fps_ * 1'000'000'000 + index % fps_ * 1'000'000'000 / fps_;
    }

    const int fps_;
    int64_t originNs_{}, frame_{-1};
    int debt_{};
};

} // namespace kirakara::show::android
