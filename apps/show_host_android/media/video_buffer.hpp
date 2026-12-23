#pragma once

#include <algorithm>
#include <cstdint>

namespace kirakara::show::android {

// Only the current picture and still-owned decoder outputs count. Native Stage
// may hold a picture across a sparse PTS gap. Cast needs a continuous prefix.
struct VideoBuffer {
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

    bool tail(int64_t untilUs, int64_t durationUs) const {
        return frames && (eos || (durationUs > 0 && untilUs + toleranceUs >= durationUs));
    }
};

} // namespace kirakara::show::android
