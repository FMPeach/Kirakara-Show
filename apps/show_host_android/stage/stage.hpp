#pragma once

#include "kirakara/show/config.hpp"
#include "kirakara/show/skia/lyric_renderer.hpp"
#include "kirakara/show/skia/song_title_renderer.hpp"

#include <string_view>

class SkCanvas;
namespace kirakara::show::android {

// Owned by the render thread. Both the raster check and the GPU stage use this path.
class Stage {
public:
    bool load(std::string_view project, const skia::FontCollection& fonts = {});
    bool draw(SkCanvas* canvas, unsigned width, unsigned height, double position);

private:
    PreparedDocument document_;
    AppConfig config_;
    skia::LyricRenderer lyric_;
    skia::SongTitleRenderer title_;
    bool ready_{};
};

} // namespace kirakara::show::android
