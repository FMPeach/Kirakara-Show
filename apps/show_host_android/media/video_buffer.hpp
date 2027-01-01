#pragma once

#include "../../show_host_shared/network_refill.hpp"

#include <algorithm>
#include <cstdint>

namespace kirakara::show::android {

enum class VideoPhase { playing, priming, resuming };

struct VideoDecision {
    bool wait;
    bool acceptPosition;
};

// Only the current picture and still-owned decoder outputs count. Native Stage
// may hold a picture across a sparse PTS gap. Cast needs a continuous prefix.
struct VideoBuffer {
    static constexpr int64_t castLowUs = 33'000;
    static constexpr int64_t castHighUs = 120'000;
    static constexpr int64_t toleranceUs = 1'000'000 / 240;
    static constexpr int64_t maxGapUs = 100'000;

    int frames{};
    int64_t startUs{}, endUs{}, continuousUs{};
    bool eos{}, waitingForBytes{}, outputLimited{};

    void append(int64_t ptsUs, int64_t durationUs) {
        if (!frames) startUs = ptsUs;
        const auto end = ptsUs + durationUs;
        // The Windows decoder caps continuity tolerance at 100 ms.
        if (!frames || (endUs == continuousUs && ptsUs <= continuousUs + maxGapUs))
            continuousUs = std::max(continuousUs, end);
        endUs = std::max(endUs, end);
        ++frames;
    }

    bool covers(int64_t positionUs, int64_t untilUs) const {
        return frames && startUs <= positionUs + toleranceUs && untilUs + toleranceUs >= positionUs;
    }

    VideoDecision decide(int64_t positionUs, int64_t durationUs, VideoPhase phase, bool cast,
                         bool probing = false) const {
        const bool refill = phase == VideoPhase::priming;
        // A full-rate probe needs time to drain the inputs already in the
        // codec. Allow the same bounded lateness as a shallow output pool.
        const bool grace = probing && phase == VideoPhase::playing && !waitingForBytes &&
            frames && continuousUs == endUs;
        if (cast && !outputLimited && !grace) {
            const bool wait = castWait(positionUs, durationUs, refill);
            // At low water the last audible cursor may still be covered.
            return {wait, !wait || covers(positionUs, continuousUs)};
        }
        // A shallow codec can play without 120 ms of lookahead. It cannot
        // let the song run arbitrarily far past its newest decoded picture.
        if (cast && phase == VideoPhase::playing && !tail(endUs, durationUs)
                && positionUs - endUs >= castHighUs)
            return {true, false};
        const bool wait = stageWait(positionUs, durationUs, phase == VideoPhase::playing, refill);
        return {wait, !wait};
    }

    VideoDecision playback(int64_t positionUs, int64_t durationUs, VideoPhase phase,
                           bool cast, host::NetworkRefill& refill, double now,
                           bool cacheComplete, bool probing = false) const {
        auto decision = decide(positionUs, durationUs, phase, cast, probing);
        if (phase == VideoPhase::playing) {
            if (decision.wait) refill.begin(now, waitingForBytes);
        } else {
            const bool complete = cacheComplete ||
                tail(cast && !outputLimited ? continuousUs : endUs, durationUs);
            decision.wait = refill.wait(now, decision.wait, waitingForBytes, complete);
        }
        return decision;
    }

    bool stageRunway(int64_t positionUs) const {
        const auto ahead = endUs - positionUs;
        return ahead >= 100'000 || (frames >= 5 && ahead > toleranceUs);
    }

    // Byte starvation only matters once the current picture runs out.
    // In particular a read further ahead cannot veto an already safe resume.
    bool stageWait(int64_t positionUs, int64_t durationUs, bool running, bool refill) const {
        if (eos && frames) return false;
        const bool covered = covers(positionUs, endUs);
        if (running) return !covered && waitingForBytes;
        if (!covered) return true;
        return refill && !outputLimited && !stageRunway(positionUs) && !tail(endUs, durationUs);
    }

    bool castWait(int64_t positionUs, int64_t durationUs, bool refill) const {
        if (tail(continuousUs, durationUs)) return false;
        if (!covers(positionUs, continuousUs)) return true;
        const auto ahead = continuousUs - positionUs;
        return refill ? ahead < castHighUs : ahead <= castLowUs;
    }

    bool tail(int64_t untilUs, int64_t durationUs) const {
        return frames && (eos || (durationUs > 0 && untilUs + toleranceUs >= durationUs));
    }
};

template <class Frame>
int videoFramesDue(const Frame* frames, int count, int64_t positionUs, bool first) {
    // Match Windows picture selection and Android decoded coverage. Timestamp
    // rounding within 1/240 s must not postpone a picture by a whole render tick.
    const auto limit = positionUs + VideoBuffer::toleranceUs;
    int due = 0;
    while (due < count && frames[due].pts <= limit) ++due;
    return !due && first && count ? 1 : due;
}

} // namespace kirakara::show::android
