#pragma once

#include <optional>

namespace kirakara::show::host {

// Only a running program can enter a refill. Cold starts, seeks and ordinary
// decoder delays keep their own frame gates. All times are monotonic seconds.
class NetworkRefill {
public:
    void begin(double now, bool waiting_for_bytes) noexcept {
        started_ = now;
        network_ = waiting_for_bytes;
    }

    void cancel() noexcept { started_.reset(); }
    bool pending() const noexcept { return started_.has_value() && network_; }

    bool wait(double now, bool need_frames, bool waiting_for_bytes,
              bool complete) noexcept {
        if (!started_) return need_frames;
        // The HTTP byte monitor may confirm a stall after Cast hit low water.
        // Read-ahead alone must not turn an already recovered frame into a wait.
        if (need_frames) {
            network_ |= waiting_for_bytes;
            return true;
        }
        if (network_ && !complete) {
            const bool repeated = resumed_ && *started_ - *resumed_ < 10.0;
            if (now < *started_ + (repeated ? 2.0 : 1.0)) return true;
            resumed_ = now;
        }
        cancel();
        return false;
    }

private:
    std::optional<double> started_;
    std::optional<double> resumed_;
    bool network_{};
};

} // namespace kirakara::show::host
