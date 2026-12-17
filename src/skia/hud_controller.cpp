#include "kirakara/show/skia/hud_state.hpp"

#include <algorithm>
#include <cmath>

namespace kirakara::show::skia {

HudActionAppearance evaluate_hud_action(
        const HudActionEvent* event, double now) noexcept {
    if (!event || event->action == HudAction::none) return {};
    if (event->action == HudAction::pause) return {event->action, 1.0F, false, 0.0};
    const double hold_until = event->started + 3.0;
    if (now < hold_until) return {event->action, 1.0F, false, hold_until};
    if (event->pause_active) return {HudAction::pause, 1.0F, false, 0.0};
    const double end_at = hold_until + 0.200;
    if (now >= end_at) return {};
    return {
        event->action,
        static_cast<float>(std::clamp((end_at - now) / 0.200, 0.0, 1.0)),
        true,
        0.0,
    };
}

HudPresentation HudController::presentation() const noexcept {
    const float progress = tail_triggered_
        ? static_cast<float>(std::clamp(tail_remaining_ / 10.0, 0.0, 1.0))
        : 0.0F;
    return {
        tail_triggered_ || takeover_remaining_ > 0.0,
        progress,
        instance_,
        last_now_,
        true,
    };
}

HudPresentation HudController::update(const HudClockInput& in) {
    std::lock_guard lock(mutex_);
    if (!std::isfinite(in.position) || !std::isfinite(in.duration)
            || !std::isfinite(in.monotonic_seconds)) {
        auto result = presentation();
        if (std::isfinite(in.monotonic_seconds)) {
            result.monotonic_seconds = in.monotonic_seconds;
        }
        return result;
    }

    const auto remember = [&] {
        last_now_ = in.monotonic_seconds;
        last_position_ = in.position;
        last_duration_ = in.duration;
        was_advancing_ = in.advancing;
        initialized_ = true;
    };

    if (!in.active) {
        if (in.holding_previous_output) {
            last_now_ = in.monotonic_seconds;
            was_advancing_ = false;
            return presentation();
        }
        takeover_remaining_ = 0.0;
        tail_remaining_ = 0.0;
        tail_triggered_ = false;
        discontinuity_ = in.discontinuity_revision;
        remember();
        return presentation();
    }

    if (in.program_instance != instance_) {
        if (!in.taken_over) {
            last_now_ = in.monotonic_seconds;
            was_advancing_ = false;
            return presentation();
        }
        instance_ = in.program_instance;
        discontinuity_ = in.discontinuity_revision;
        takeover_remaining_ = 3.0;
        tail_triggered_ = false;
        tail_remaining_ = 0.0;
        if (in.duration > 0.0 && in.duration <= 10.0) {
            tail_triggered_ = true;
            tail_remaining_ = std::clamp(in.duration - in.position, 0.0, 10.0);
        }
        remember();
        return presentation();
    }

    if (!initialized_ || discontinuity_ != in.discontinuity_revision) {
        discontinuity_ = in.discontinuity_revision;
        remember();
        return presentation();
    }

    const double elapsed = in.advancing && was_advancing_
        ? std::max(0.0, in.monotonic_seconds - last_now_)
        : 0.0;
    takeover_remaining_ = std::max(0.0, takeover_remaining_ - elapsed);

    if (tail_triggered_) {
        tail_remaining_ = std::max(0.0, tail_remaining_ - elapsed);
    } else if (in.advancing && was_advancing_ && last_duration_ > 0.0 && in.duration > 0.0
            && last_position_ < in.duration - 10.0 && in.position >= in.duration - 10.0
            && in.position >= last_position_) {
        tail_triggered_ = true;
        tail_remaining_ = std::clamp(in.duration - in.position, 0.0, 10.0);
    }

    remember();
    return presentation();
}

HudAppearance HudTransition::evaluate(double now) {
    constexpr double fade_seconds = kHudFadeSeconds;
    double elapsed = std::max(0.0, now - started_);
    if (phase_ == Phase::fade_out && elapsed + 1e-9 >= fade_seconds) {
        current_ = target_;
        phase_ = current_ == HudScene::hidden ? Phase::steady : Phase::fade_in;
        started_ += fade_seconds;
        from_opacity_ = 0.0F;
        elapsed = std::max(0.0, now - started_);
    }
    if (phase_ == Phase::fade_in && elapsed + 1e-9 >= fade_seconds) {
        phase_ = Phase::steady;
    }
    if (phase_ == Phase::steady) {
        return {current_, current_ == HudScene::hidden ? 0.0F : 1.0F, false};
    }
    const float t = static_cast<float>(std::clamp(elapsed / fade_seconds, 0.0, 1.0));
    return {
        current_,
        phase_ == Phase::fade_out
            ? from_opacity_ * (1.0F - t)
            : from_opacity_ + (1.0F - from_opacity_) * t,
        true,
    };
}

HudAppearance HudTransition::update(const HudTransitionInput& in) {
    if (!std::isfinite(in.monotonic_seconds)) return evaluate(started_);
    const double now = in.monotonic_seconds;
    const auto allowed = [&](HudScene scene) {
        return scene == HudScene::qr ? in.qr_available
            : scene == HudScene::queue ? in.queue_available : true;
    };
    const HudScene desired = allowed(in.desired) ? in.desired : HudScene::hidden;
    auto view = evaluate(now);
    if (!allowed(current_)) {
        current_ = HudScene::hidden;
        target_ = HudScene::hidden;
        phase_ = Phase::steady;
        view = {};
    }
    if (!in.enabled) {
        current_ = desired;
        target_ = desired;
        phase_ = Phase::steady;
        return evaluate(now);
    }
    if (desired != target_) {
        target_ = desired;
        started_ = now;
        if (current_ == HudScene::hidden) {
            current_ = desired;
            phase_ = desired == HudScene::qr ? Phase::steady : Phase::fade_in;
            from_opacity_ = 0.0F;
        } else if (current_ == desired) {
            phase_ = Phase::fade_in;
            from_opacity_ = view.opacity;
        } else {
            phase_ = Phase::fade_out;
            from_opacity_ = view.opacity;
        }
    }
    return evaluate(now);
}

}
