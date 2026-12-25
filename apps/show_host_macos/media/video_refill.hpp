#pragma once

#include "../../show_host_shared/network_refill.hpp"

namespace kirakara::show::macos {

// AVPlayer may report a network stall as either paused or waiting. Only
// rebuffer after actual playback, never while opening or re-positioning.
class VideoRefill {
public:
    void pause() noexcept {
        running_ = false;
        gate_.cancel();
    }

    bool observe(double now, bool playing, bool exhausted, bool complete) noexcept {
        if (gate_.pending()) return false;
        if (playing) {
            running_ = true;
            return false;
        }
        if (!running_ || !exhausted) return false;
        running_ = false;
        if (complete) return false;
        gate_.begin(now, true);
        return true;
    }

    bool running() const noexcept { return running_; }
    bool pending() const noexcept { return gate_.pending(); }

    // Include the scheduled lead in the hold rather than adding it twice.
    bool wait(double now, double lead, bool ready, bool complete) noexcept {
        return gate_.wait(now + lead, !ready, false, complete);
    }

private:
    bool running_{};
    host::NetworkRefill gate_;
};

} // namespace kirakara::show::macos
