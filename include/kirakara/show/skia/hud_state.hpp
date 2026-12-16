#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace kirakara::show::skia {

inline constexpr std::uint32_t kHudAbiVersion = 1;
inline constexpr std::size_t kHudMaxQrBytes = 4U * 1024U * 1024U;
inline constexpr std::uint32_t kHudMaxQrPixels = 2048;
inline constexpr std::uint32_t kHudMaxQrModules = 185;
inline constexpr std::size_t kHudMaxQueueItems = 4;
inline constexpr std::size_t kHudMaxTextUnits = 512;
inline constexpr std::size_t kAnnouncementMaxTextUnits = 16384;
inline constexpr double kHudFadeSeconds = 0.150;
inline constexpr float kHudTop = 40.0F;
inline constexpr float kHudRight = 50.0F;

[[nodiscard]] inline float hud_scale(std::uint32_t width,
        std::uint32_t height) noexcept {
    const float sx = static_cast<float>(width) / 1920.0F;
    const float sy = static_cast<float>(height) / 1080.0F;
    return sx < sy ? sx : sy;
}

struct HudOptions {
    bool qr_enabled{};
    bool queue_enabled{};
    bool announcement_enabled{};
    bool operator==(const HudOptions&) const = default;
};

struct HudQrImage {
    std::uint64_t revision{};
    std::uint64_t network_revision{};
    std::uint32_t pixel_size{};
    std::uint32_t modules{};
    std::vector<std::uint8_t> png;

    [[nodiscard]] bool valid() const noexcept {
        return revision != 0 && pixel_size > 0
            && pixel_size <= kHudMaxQrPixels && modules > 0
            && modules <= kHudMaxQrModules && pixel_size % modules == 0
            && !png.empty() && png.size() <= kHudMaxQrBytes;
    }
};

struct HudQueueItem {
    std::wstring title;
    std::wstring artist;
    bool operator==(const HudQueueItem&) const = default;
};

struct HudState {
    std::uint64_t revision{};
    HudOptions options;
    std::shared_ptr<const HudQrImage> qr;
    std::wstring network_name;
    bool network_wifi{};
    std::vector<HudQueueItem> queue;
    HudQueueItem current;

    [[nodiscard]] bool same_content(const HudState& other) const noexcept {
        return options == other.options && network_name == other.network_name
            && network_wifi == other.network_wifi && queue == other.queue
            && current == other.current;
    }

    [[nodiscard]] bool valid() const noexcept {
        if ((qr && !qr->valid()) || network_name.size() > kHudMaxTextUnits
                || current.title.size() > kHudMaxTextUnits
                || current.artist.size() > kHudMaxTextUnits
                || queue.size() > kHudMaxQueueItems) {
            return false;
        }
        for (const auto& item : queue) {
            if (item.title.size() > kHudMaxTextUnits
                    || item.artist.size() > kHudMaxTextUnits) {
                return false;
            }
        }
        return true;
    }
};

struct AnnouncementText {
    std::uint64_t submission{};
    bool visible{};
    std::wstring text;
};

struct HudClockInput {
    std::uint64_t program_instance{};
    std::uint64_t discontinuity_revision{};
    double position{};
    double duration{};
    double monotonic_seconds{};
    bool active{};
    bool advancing{};
    bool taken_over{};
    bool holding_previous_output{};
};

struct HudPresentation {
    bool queue_visible{};
    float progress{1.0F};
    std::uint64_t program_instance{};
    double monotonic_seconds{};
    bool transitions_enabled{};
};

enum class HudScene {
    hidden,
    qr,
    queue,
};

struct HudTransitionInput {
    HudScene desired{HudScene::hidden};
    std::uint64_t program_instance{};
    double monotonic_seconds{};
    bool enabled{};
    bool qr_available{true};
    bool queue_available{true};
};

struct HudAppearance {
    HudScene scene{HudScene::hidden};
    float opacity{};
    bool animating{};
};

enum class HudAction : std::uint32_t {
    none,
    play,
    pause,
    replay,
    skip,
    vocal,
    accompaniment,
    volume_up,
    volume_down,
    pitch_up,
    pitch_down,
};

[[nodiscard]] constexpr bool is_hud_audio_action(HudAction action) noexcept {
    return action >= HudAction::vocal && action <= HudAction::pitch_down;
}

struct HudActionEvent {
    HudAction action{};
    std::uint64_t sequence{};
    double started{};
    bool pause_active{};
};

struct HudActionAppearance {
    HudAction action{};
    float opacity{};
    bool animating{};
    double next_deadline{};
};

[[nodiscard]] HudActionAppearance evaluate_hud_action(
    const HudActionEvent* event, double now) noexcept;

class HudTransition {
public:
    HudAppearance update(const HudTransitionInput& input);

private:
    enum class Phase {
        steady,
        fade_out,
        fade_in,
    };

    HudAppearance evaluate(double now);

    HudScene current_{HudScene::hidden};
    HudScene target_{HudScene::hidden};
    Phase phase_{Phase::steady};
    double started_{};
    float from_opacity_{};
};

class HudController {
public:
    HudPresentation update(const HudClockInput& input);

private:
    HudPresentation presentation() const noexcept;

    std::mutex mutex_;
    std::uint64_t instance_{};
    std::uint64_t discontinuity_{};
    double last_now_{};
    double last_position_{};
    double last_duration_{};
    double takeover_remaining_{};
    double tail_remaining_{};
    bool initialized_{};
    bool was_advancing_{};
    bool tail_triggered_{};
};

struct AnnouncementScrollSample {
    double x{};
    bool valid{};
};

class AnnouncementScroll {
public:
    static constexpr double speed = 62.0;

    void hide() noexcept { showing_ = false; }

    [[nodiscard]] AnnouncementScrollSample sample(std::uint64_t submission,
            double width, double text_width, double now) noexcept {
        if (!std::isfinite(now) || !std::isfinite(width)
                || !std::isfinite(text_width) || width <= 0.0 || text_width <= 0.0) {
            hide();
            return {};
        }
        if (!showing_ || submission != submission_ || width != width_
                || text_width != text_width_ || now < last_now_) {
            started_ = now;
        }
        showing_ = true;
        submission_ = submission;
        width_ = width;
        text_width_ = text_width;
        last_now_ = now;
        const double distance = std::max(0.0, now - started_) * speed;
        const double travel = width + text_width;
        return {width - std::fmod(distance, travel), true};
    }

private:
    bool showing_{};
    std::uint64_t submission_{};
    double width_{};
    double text_width_{};
    double started_{};
    double last_now_{};
};

}
