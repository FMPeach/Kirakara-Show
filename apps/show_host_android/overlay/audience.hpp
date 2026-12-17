#pragma once
#include <kirakara/show/skia/hud_renderer.hpp>
#include <chrono>

namespace kirakara::show::android {

struct Audience {
    skia::HudState hud;
    skia::AnnouncementText ticker;
    skia::HudActionEvent action;
    static double seconds() {
        return std::chrono::duration<double>(
            std::chrono::steady_clock::now().time_since_epoch()).count();
    }
};

// Lives only for the encoder surface. The controller preview is never a HUD target.
struct AudienceRenderer {
    skia::HudController controller;
    skia::HudRenderer cards;
    skia::HudActionRenderer icons;
    skia::AnnouncementRenderer ticker;

    bool init() {
        return cards.initialize() && icons.initialize() && ticker.initialize();
    }
    skia::HudLayers render(const Audience& state, uint32_t w, uint32_t h, skia::HudClockInput clock) {
        const auto presentation = controller.update(clock);
        const double now = presentation.monotonic_seconds;
        skia::HudLayers result;
        result.card = cards.render(w, h, &state.hud, state.hud.qr, !!state.hud.qr, presentation);
        result.announcement = ticker.render(w, h, &state.ticker, state.hud.options.announcement_enabled,
                                            result.card, now);
        result.action = icons.render(w, h, result.card, skia::evaluate_hud_action(&state.action, now));
        return result;
    }
};

} // namespace kirakara::show::android
