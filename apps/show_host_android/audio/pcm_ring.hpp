#pragma once

#include "../cast/cast_timing.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>

namespace kirakara::show::android {

constexpr int sampleRate = 48000;
constexpr int blockFrames = 480;

struct Stereo {
    float left, right;
};

// Count audible program demand only. Keepalive never calls the consumer;
// muted playback still consumes PCM, and padding past EOS isn't a shortage.
struct CastPcmStats {
    int64_t requested{}, received{};

    void record(int frames, int copied, bool muted, bool atEnd) {
        if (muted) return;
        requested += atEnd ? copied : frames;
        received += copied;
    }
};

// One decoder, one consumer (AAudio or Cast). Route changes retire the old
// consumer before resetting the cursors. Only the final block may be short.
class PcmRing {
public:
    static constexpr int localTarget = 12 * blockFrames;
    // Cover a full debt even after two 30 Hz pulls without a producer wake,
    // allowing one block of slack for non-aligned reads. Round up to 280 ms.
    static constexpr int reserve = sampleRate * CastTiming::maxCatchUpMs / 1000
                                 + 2 * (sampleRate / 30) + blockFrames;
    static constexpr int castTarget = (reserve + blockFrames - 1) / blockFrames * blockFrames;
    static constexpr int capacity = std::max(localTarget, castTarget);

    void reset() { read_ = written_ = 0; }
    int64_t consumed() const { return read_.load(std::memory_order_acquire); }
    int64_t produced() const { return written_.load(std::memory_order_acquire); }
    bool primed() const { return produced() >= 6 * blockFrames; }

    bool canFill(bool casting) const {
        const auto target = casting ? castTarget : localTarget;
        return produced() - consumed() <= target - blockFrames;
    }
    Stereo* writeBlock() { return samples_.data() + produced() % capacity; }
    void publish(int count) {
        written_.store(written_.load(std::memory_order_relaxed) + count, std::memory_order_release);
    }

    // Publish consumption only after updating the device / program clock.
    int copy(Stereo* out, int frames, float gain) const {
        const auto begin = read_.load(std::memory_order_relaxed);
        const int count = static_cast<int>(std::min<int64_t>(frames, produced() - begin));
        for (int i = 0; i < count; ++i) {
            const auto s = samples_[(begin + i) % capacity];
            out[i] = {s.left * gain, s.right * gain};
        }
        std::fill(out + count, out + frames, Stereo{});
        return count;
    }
    void consume(int count) {
        read_.store(read_.load(std::memory_order_relaxed) + count, std::memory_order_release);
    }

private:
    std::array<Stereo, capacity> samples_;
    std::atomic<int64_t> read_{}, written_{};
};

} // namespace kirakara::show::android
