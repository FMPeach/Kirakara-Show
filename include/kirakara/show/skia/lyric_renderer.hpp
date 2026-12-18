#pragma once

#include "kirakara/show/skia/font_directory.hpp"

#include "kirakara/show/renderer.hpp"
#include "kirakara/show/render_style.hpp"
#include "kirakara/show/types.hpp"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace kirakara::show::skia {

class LyricRenderer final : public kirakara::show::IRenderer {
public:
    LyricRenderer();
    ~LyricRenderer() override;

    LyricRenderer(const LyricRenderer&) = delete;
    LyricRenderer& operator=(const LyricRenderer&) = delete;
    LyricRenderer(LyricRenderer&&) noexcept;
    LyricRenderer& operator=(LyricRenderer&&) noexcept;

    [[nodiscard]] bool initialize() override;
    [[nodiscard]] bool initialize(const FontCollection& fonts);
    void shutdown() override;

    void set_font_family(std::wstring family) override;
    void set_font_families(std::vector<std::wstring> families);
    [[nodiscard]] const std::wstring& font_family() const noexcept override;
    [[nodiscard]] const std::vector<std::wstring>& font_families() const noexcept;
    [[nodiscard]] RendererBackendInfo backend_info() const noexcept override;
    [[nodiscard]] bool attach_target(const NativeRenderTarget& target) override;
    [[nodiscard]] bool attach_canvas(void* skia_canvas,
        std::uint32_t canvas_width = 0, std::uint32_t canvas_height = 0,
        float dpi_scale = 1.0F);
    [[nodiscard]] bool attach_rgba8_buffer(void* pixels,
        std::uint32_t width, std::uint32_t height, float dpi_scale = 1.0F);
    [[nodiscard]] bool attach_pixel_buffer(void* pixels,
        std::uint32_t width, std::uint32_t height,
        std::size_t row_bytes = 0, bool bgra = false, float dpi_scale = 1.0F);

    [[nodiscard]] bool render(const PreparedDocument& document,
        Seconds current_time, const EngineConfig& config,
        const RenderStyle& style) override;
    [[nodiscard]] bool render_overlay(const PreparedDocument& document,
        Seconds current_time, const EngineConfig& config,
        const RenderStyle& style);
    [[nodiscard]] bool render_overlay_frame(
        const PreparedDocument& document,
        const FrameState& frame,
        Seconds current_time,
        const EngineConfig& config,
        const RenderStyle& style);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}
