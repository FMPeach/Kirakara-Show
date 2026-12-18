#pragma once

#include "kirakara/show/skia/font_directory.hpp"

#include "kirakara/show/renderer.hpp"
#include "kirakara/show/song_title.hpp"

#include <cstddef>
#include <cstdint>
#include <memory>

namespace kirakara::show::skia {

class SongTitleRenderer {
public:
    SongTitleRenderer();
    ~SongTitleRenderer();

    SongTitleRenderer(const SongTitleRenderer&) = delete;
    SongTitleRenderer& operator=(const SongTitleRenderer&) = delete;
    SongTitleRenderer(SongTitleRenderer&&) noexcept;
    SongTitleRenderer& operator=(SongTitleRenderer&&) noexcept;

    [[nodiscard]] bool initialize();
    [[nodiscard]] bool initialize(const FontCollection& fonts);
    void shutdown();
    void invalidate_block_cache() noexcept;
    [[nodiscard]] bool attach_target(const NativeRenderTarget& target);
    [[nodiscard]] bool attach_canvas(void* skia_canvas,
        std::uint32_t canvas_width = 0, std::uint32_t canvas_height = 0,
        float dpi_scale = 1.0F);
    [[nodiscard]] bool attach_pixel_buffer(void* pixels,
        std::uint32_t width, std::uint32_t height,
        std::size_t row_bytes = 0, bool bgra = false, float dpi_scale = 1.0F);
    [[nodiscard]] bool render(const SongTitleConfig& config,
        Seconds project_time, Seconds lyric_fade_duration);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}
