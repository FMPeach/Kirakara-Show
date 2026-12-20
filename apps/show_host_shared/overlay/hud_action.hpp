#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>

namespace kirakara::show::host {

enum class HudAction : std::uint32_t {
    none, play, pause, replay, skip, vocal, accompaniment, volume_up, volume_down,
    pitch_up, pitch_down,
    buffering, // Internal tile, not a command accepted by notify_playback_action.
};

[[nodiscard]] constexpr bool is_hud_audio_action(HudAction action) noexcept {
    return action >= HudAction::vocal && action <= HudAction::pitch_down;
}

struct HudActionEvent {
    HudAction action{};
    std::uint64_t sequence{};
    double started{};
    bool pause_active{};
    bool buffering{};
    std::uint64_t bytes_per_second{};

    void notify(HudAction kind, std::uint64_t next, double now) noexcept {
        if (next <= sequence) return;
        const bool adjustment = is_hud_audio_action(kind);
        pause_active = kind == HudAction::pause || (adjustment && pause_active);
        buffering = adjustment && buffering;
        action = kind;
        sequence = next;
        started = now;
    }

    // Updates do not consume action sequence numbers or restart a temporary
    // volume/track indicator. Zero rate is a valid, visible stalled transfer.
    bool set_buffering(bool visible, std::uint64_t rate, double now) noexcept {
        if (buffering == visible && (!visible || bytes_per_second == rate)) return false;
        if (visible) {
            if (pause_active) return false;
            bytes_per_second = rate;
            if (!buffering) {
                action = HudAction::buffering;
                started = now;
            }
        } else if (action == HudAction::buffering || now >= started + 3.0) {
            action = HudAction::buffering;
            started = now; // Fade the last speed, including after an adjustment.
        }
        buffering = visible;
        return true;
    }
};

struct HudActionAppearance {
    HudAction action{};
    float opacity{};
    bool animating{};
    double next_deadline{};
    std::uint64_t bytes_per_second{};
};

[[nodiscard]] inline HudActionAppearance evaluate_hud_action(
        const HudActionEvent* event, double now) noexcept {
    if (!event || event->action == HudAction::none) return {};
    if (event->action == HudAction::pause) return {event->action, 1};
    const bool wait_tile = event->action == HudAction::buffering;
    const double hold_until = event->started + (wait_tile ? 0.0 : 3.0);
    if (!wait_tile && now < hold_until) return {event->action, 1, false, hold_until};
    if (event->pause_active) return {HudAction::pause, 1};
    if (event->buffering) return {HudAction::buffering, 1, false, 0, event->bytes_per_second};
    const double end_at = hold_until + 0.200;
    if (now >= end_at) return {};
    return {event->action, static_cast<float>(std::clamp((end_at - now) / 0.200, 0.0, 1.0)),
        true, 0, wait_tile ? event->bytes_per_second : 0};
}

inline std::wstring hud_download_rate(std::uint64_t bytes) {
    if (!bytes) return L"0 KB/s";
    if (bytes < 1024) return std::to_wstring(bytes) + L" B/s";
    const auto kb = bytes / 1024;
    if (kb < 1024) return std::to_wstring(kb) + L" KB/s";
    const auto tenths = (kb * 10 + 512) / 1024;
    if (tenths >= 10000) return L"999+ MB/s";
    return std::to_wstring(tenths / 10) + L"." + std::to_wstring(tenths % 10) + L" MB/s";
}

// A static ring on the 128 px action tile; no animation timer while stalled.
template<class Draw>
void draw_buffering_ring(Draw dot) {
    for (int i = 0; i < 10; ++i) {
        const float angle = i * 0.62831853F;
        dot(64.0F + 15.0F * std::sin(angle), 43.0F - 15.0F * std::cos(angle),
            2.9F, 0.19F + 0.09F * i);
    }
}

struct HudRateLabel {
    std::uint64_t bytes_per_second{};
    std::wstring text;

    bool update(std::uint64_t rate) {
        if (!text.empty() && bytes_per_second == rate) return false;
        bytes_per_second = rate;
        auto next = hud_download_rate(rate);
        if (next == text) return false;
        text.swap(next);
        return true;
    }
};

} // namespace kirakara::show::host
