#pragma once
#include "../../show_host_shared/overlay/hud_action.hpp"
#include <cstdint>
#include <mutex>

inline constexpr double kHostHudFadeSeconds = .150;

struct HostHudClockInput {
    std::uint64_t program_instance{};
    std::uint64_t discontinuity_revision{};
    double position{}, duration{}, monotonic_seconds{};
    bool active{}, advancing{}, taken_over{};
    bool holding_previous_output{};
};
struct HostHudPresentation {
    bool queue_visible{};
    float progress{1};
    std::uint64_t program_instance{};
    double monotonic_seconds{};
    bool transitions_enabled{};
};

enum class HostHudScene { hidden, qr, queue };
struct HostHudTransitionInput {
    HostHudScene desired{HostHudScene::hidden};
    std::uint64_t program_instance{};
    double monotonic_seconds{};
    bool enabled{}, qr_available{true}, queue_available{true};
};
struct HostHudAppearance {
    HostHudScene scene{HostHudScene::hidden};
    float opacity{};
    bool animating{};
};

using HostHudAction = kirakara::show::host::HudAction;
using HostHudActionEvent = kirakara::show::host::HudActionEvent;
using HostHudActionAppearance = kirakara::show::host::HudActionAppearance;

[[nodiscard]] constexpr bool is_host_hud_audio_action(HostHudAction action) noexcept {
    return kirakara::show::host::is_hud_audio_action(action);
}

[[nodiscard]] inline HostHudActionAppearance evaluate_host_hud_action(
        const HostHudActionEvent* event, double now) noexcept {
    return kirakara::show::host::evaluate_hud_action(event, now);
}

// Whole-card opacity follows scene changes. Row-content blending belongs to
// the renderer; metadata updates never restart this transition or a countdown.
class HostHudTransition {
public:
    HostHudAppearance update(const HostHudTransitionInput& input);
private:
    enum class Phase { steady, fade_out, fade_in };
    HostHudAppearance evaluate(double now);
    HostHudScene current_{HostHudScene::hidden}, target_{HostHudScene::hidden};
    Phase phase_{Phase::steady};
    double started_{};
    float from_opacity_{};
};

// Shared, bounded state across output-mode changes. Never controls media clocks.
class HostHudController {
public:
    HostHudPresentation update(const HostHudClockInput& input);
private:
    HostHudPresentation presentation() const noexcept;
    std::mutex mutex_;
    std::uint64_t instance_{}, discontinuity_{};
    double last_now_{}, last_position_{}, last_duration_{};
    double takeover_remaining_{}, tail_remaining_{};
    bool initialized_{}, was_advancing_{}, tail_triggered_{};
};
