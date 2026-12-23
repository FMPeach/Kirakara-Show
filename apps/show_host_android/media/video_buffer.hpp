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
    bool eos{}, waitingForBytes{};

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

    bool tail(int64_t untilUs, int64_t durationUs) const {
        return frames && (eos || (durationUs > 0 && untilUs + toleranceUs >= durationUs));
    }
};

} // namespace kirakara::show::android
