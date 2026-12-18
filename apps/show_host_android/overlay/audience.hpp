#pragma once
#include "../../show_host_shared/overlay/hud_renderer.hpp"
#include <chrono>

namespace kirakara::show::android {

struct Audience {
    host::HudState hud;
    host::AnnouncementText ticker;
    host::HudActionEvent action;
    static double seconds() {
        return std::chrono::duration<double>(
            std::chrono::steady_clock::now().time_since_epoch()).count();
    }
};

// Lives only for the encoder surface. The controller preview is never a HUD target.
struct AudienceRenderer {
    host::HudController controller;
    host::HudRenderer cards;
    host::HudActionRenderer icons;
    host::AnnouncementRenderer ticker;

    bool init(const skia::FontCollection& fonts) {
        return cards.initialize(fonts) && icons.initialize(fonts) && ticker.initialize(fonts);
    }
    host::HudLayers render(const Audience& state, uint32_t w, uint32_t h, host::HudClockInput clock) {
        const auto presentation = controller.update(clock);
        const double now = presentation.monotonic_seconds;
        host::HudLayers result;
        result.card = cards.render(w, h, &state.hud, state.hud.qr, !!state.hud.qr, presentation);
        result.announcement = ticker.render(w, h, &state.ticker, state.hud.options.announcement_enabled,
                                            result.card, now);
        result.action = icons.render(w, h, result.card, host::evaluate_hud_action(&state.action, now));
        return result;
    }
};

} // namespace kirakara::show::android
