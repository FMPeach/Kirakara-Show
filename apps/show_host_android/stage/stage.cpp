#include "stage.hpp"
#include "kirakara/show/project_parser.hpp"

#include <include/core/SkCanvas.h>

namespace kirakara::show::android {

bool Stage::load(std::string_view text, const skia::FontCollection& fonts) {
    if (!ready_) {
        if (!lyric_.initialize(fonts) || !title_.initialize(fonts)) return false;
        ready_ = true;
    }
    auto parsed = parse_project_text(text, default_app_config());
    document_ = std::move(parsed.document);
    config_ = std::move(parsed.config);
    if (config_.font_families.empty()) lyric_.set_font_family(config_.font_family);
    else lyric_.set_font_families(config_.font_families);
    title_.invalidate_block_cache();
    return true;
}

bool Stage::draw(SkCanvas* canvas, unsigned width, unsigned height, double position) {
    if (!ready_ || !canvas || !width || !height) return false;
    if (!document_.lines.empty()) {
        SkAutoCanvasRestore save(canvas, true);
        canvas->resetMatrix();
        if (!lyric_.attach_canvas(canvas, width, height) ||
            !lyric_.render_overlay(document_, position, config_.engine, config_.style)) return false;
    }
    if (config_.song_title.enabled && !config_.song_title.blocks.empty()) {
        SkAutoCanvasRestore save(canvas, true);
        canvas->resetMatrix();
        if (!title_.attach_canvas(canvas, width, height) ||
            !title_.render(config_.song_title, position, config_.engine.fade_duration)) return false;
    }
    return true;
}

} // namespace kirakara::show::android
