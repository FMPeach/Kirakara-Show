#pragma once

#include "kirakara/show/win32/font_directory.hpp"

#include "kirakara/show/song_title.hpp"

#include <memory>
#include <cstdint>

namespace kirakara::show::win32 {

// Direct2D renderer for parser-normalized text blocks. It intentionally knows
// nothing about KRL editor groups, and it preserves existing target pixels.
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
    // Drops whole-block bitmaps whose layout belongs to the previous song.
    // Reusable glyph geometry and line metrics stay warm.
    void invalidate_block_cache() noexcept;
    [[nodiscard]] bool attach_native_target(void* d2d_render_target,
        std::uint32_t canvas_width = 0, std::uint32_t canvas_height = 0);
    [[nodiscard]] bool render(const SongTitleConfig& config,
        Seconds project_time, Seconds lyric_fade_duration);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace kirakara::show::win32
