#pragma once

#include "hud_state.hpp"
#include "kirakara/show/skia/font_directory.hpp"

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace kirakara::show::host {

struct HudFrame {
    const void* skia_image{};
    std::uint32_t x{};
    std::uint32_t y{};
    std::uint32_t width{};
    std::uint32_t height{};
    std::uint64_t revision{};
    bool visible{};
    float opacity{1.0F};
    bool animating{};
    bool layout_ready{};
    HudScene scene{HudScene::hidden};
    HudScene target_scene{HudScene::hidden};

    [[nodiscard]] bool same_bounds(const HudFrame& other) const noexcept {
        return x == other.x && y == other.y
            && width == other.width && height == other.height;
    }

    [[nodiscard]] bool same_pixels(const HudFrame& other) const noexcept {
        return visible == other.visible && (!visible
            || (same_bounds(other) && skia_image == other.skia_image
                && revision == other.revision && opacity == other.opacity));
    }
};

struct HudLayers {
    HudFrame card;
    HudFrame action;
    HudFrame announcement;
};

[[nodiscard]] bool draw_hud_frame(void* skia_canvas, const HudFrame& frame);
[[nodiscard]] bool draw_hud_below_program(void* skia_canvas, const HudLayers& layers);
[[nodiscard]] bool draw_hud_above_program(void* skia_canvas, const HudLayers& layers);

class HudRenderer {
public:
    HudRenderer();
    ~HudRenderer();

    HudRenderer(const HudRenderer&) = delete;
    HudRenderer& operator=(const HudRenderer&) = delete;
    HudRenderer(HudRenderer&&) noexcept;
    HudRenderer& operator=(HudRenderer&&) noexcept;

    [[nodiscard]] bool initialize(const skia::FontCollection& fonts = {});
    void set_font_families(std::vector<std::wstring> families);
    const HudFrame& render(std::uint32_t width, std::uint32_t height,
        const HudState* state, std::shared_ptr<const HudQrImage> image,
        bool lan_available, HudPresentation presentation = {});
    [[nodiscard]] bool draw(void* skia_canvas) const;
    void reset();
    [[nodiscard]] std::uint64_t rasterizations() const noexcept;
    [[nodiscard]] std::uint64_t progress_updates() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

class HudActionRenderer {
public:
    HudActionRenderer();
    ~HudActionRenderer();

    HudActionRenderer(const HudActionRenderer&) = delete;
    HudActionRenderer& operator=(const HudActionRenderer&) = delete;
    HudActionRenderer(HudActionRenderer&&) noexcept;
    HudActionRenderer& operator=(HudActionRenderer&&) noexcept;

    [[nodiscard]] bool initialize(const skia::FontCollection& fonts = {});
    void set_font_families(std::vector<std::wstring> families);
    [[nodiscard]] HudFrame render(std::uint32_t width, std::uint32_t height,
        const HudFrame& card, HudActionAppearance action);
    [[nodiscard]] bool draw(void* skia_canvas, const HudFrame& frame) const;
    void reset();
    [[nodiscard]] std::uint64_t rasterizations() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

class AnnouncementRenderer {
public:
    AnnouncementRenderer();
    ~AnnouncementRenderer();

    AnnouncementRenderer(const AnnouncementRenderer&) = delete;
    AnnouncementRenderer& operator=(const AnnouncementRenderer&) = delete;
    AnnouncementRenderer(AnnouncementRenderer&&) noexcept;
    AnnouncementRenderer& operator=(AnnouncementRenderer&&) noexcept;

    [[nodiscard]] bool initialize(const skia::FontCollection& fonts = {});
    void set_font_families(std::vector<std::wstring> families);
    const HudFrame& render(std::uint32_t width, std::uint32_t height,
        const AnnouncementText* text, bool enabled,
        const HudFrame& card, double monotonic_seconds);
    [[nodiscard]] bool draw(void* skia_canvas) const;
    void reset();
    void hide() noexcept;
    [[nodiscard]] std::uint64_t layouts() const noexcept;
    [[nodiscard]] std::uint64_t rasterizations() const noexcept;
    [[nodiscard]] double text_width() const noexcept;
    [[nodiscard]] bool visible() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}
