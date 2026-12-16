#pragma once

#include <include/core/SkCanvas.h>
#include <include/core/SkColor.h>
#include <include/core/SkPath.h>

#include <array>
#include <cstddef>

namespace kirakara::show::skia::detail {

enum class HudIcon : std::size_t {
    wifi,
    phone,
    ethernet,
    play,
    pause,
    replay,
    skip,
    vocal,
    accompaniment,
    volume_up,
    volume_down,
    count,
};

class HudSvgIcons {
public:
    bool draw(SkCanvas* canvas, HudIcon icon, float x, float y, float size);
    void reset();

private:
    struct CachedIcon {
        SkPath path;
        SkColor stroke_color{SK_ColorWHITE};
        float stroke_width{2.4F};
        bool attempted{};
        bool ready{};
    };

    std::array<CachedIcon, static_cast<std::size_t>(HudIcon::count)> icons_{};
};

}
