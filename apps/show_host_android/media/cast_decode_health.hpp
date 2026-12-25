#pragma once
#include "video_buffer.hpp"
#include <cstddef>

namespace kirakara::show::android {

// A single Annex-B AVC slice with nal_ref_idc == 0 is disposable. Leave
// reference pictures, parameter sets, multi-NAL and other formats intact.
inline bool disposableAvc(const uint8_t* bytes, size_t size) {
    if (size < 6 || bytes[0] || bytes[1] || bytes[2] || bytes[3] != 1 || bytes[4] != 0x01)
        return false;
    for (size_t i = 7; i < size; ++i)
        if (bytes[i] == 1 && !bytes[i - 1] && !bytes[i - 2]) return false;
    return true;
}

// Count distinct running -> starved transitions, not ticks spent waiting.
// A slow decoder can keep starving at the low watermark without ever
// accumulating a large PTS error because the song clock stops each time.
class CastDecodeHealth {
public:
    bool observe(int64_t nowUs, int64_t positionUs, int64_t durationUs,
                 const VideoBuffer& buffer, bool starved, bool refilling = false) {
        if (buffer.waitingForBytes || buffer.eos || buffer.endUs != buffer.continuousUs ||
                !buffer.frames || positionUs < 1'000'000 || durationUs - positionUs < 5'000'000) {
            resetWindow();
            return false;
        }
        // A suspended frame loop provides no evidence about codec throughput.
        if (nowUs - lastTick_ > 150'000 || (stalls_ && nowUs - start_ > 8'000'000)) resetWindow();
        lastTick_ = nowUs;
        if (recovering_) {
            // Never cycle codecs under sustained pressure. If a fresh one
            // also runs dry, reduce input work briefly, then retry full rate.
            const bool late = probing() && !refilling &&
                buffer.endUs - positionUs < (buffer.outputLimited ? 0 : VideoBuffer::castLowUs);
            if (!stableSince_ || starved || refilling || late) stableSince_ = nowUs;
            if (starved || late) reduceUntil_ = nowUs + 3'000'000;
            if (nowUs - stableSince_ >= 15'000'000) recovering_ = false;
            return false;
        }
        // A fully wedged codec has only one transition. Require two seconds
        // of live render ticks with no new output before the song timeout.
        if (!refilling || buffer.endUs != lastEnd_ || !stuckSince_) stuckSince_ = nowUs;
        lastEnd_ = buffer.endUs;
        if (refilling && nowUs - stuckSince_ >= 2'000'000) return true;
        if (!starved) return false;
        if (++stalls_ == 1) {
            start_ = nowUs;
            firstEnd_ = buffer.endUs;
            return false;
        }
        const auto elapsed = nowUs - start_;
        const auto decoded = buffer.endUs - firstEnd_;
        return stalls_ >= 4 && elapsed >= 4'000'000 &&
            decoded > 0 && decoded < elapsed * 85 / 100;
    }
    void beginRecovery() {
        recovering_ = true;
        resetWindow();
    }
    bool reduce(int64_t nowUs) const { return nowUs < reduceUntil_; }
    bool probing() const { return recovering_ && reduceUntil_ != 0; }

private:
    void resetWindow() {
        lastTick_ = start_ = firstEnd_ = stableSince_ = reduceUntil_ = 0;
        lastEnd_ = stuckSince_ = 0;
        stalls_ = 0;
    }

    int64_t lastTick_{}, start_{}, firstEnd_{};
    int64_t lastEnd_{}, stuckSince_{};
    unsigned stalls_{};
    bool recovering_{};
    int64_t stableSince_{}, reduceUntil_{};
};

} // namespace kirakara::show::android
