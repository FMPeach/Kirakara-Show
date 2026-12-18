#pragma once

#include "font_resolver.hpp"
#include "skia_common.hpp"
#include "skia_compat.hpp"

#include <include/core/SkCanvas.h>
#include <include/core/SkColor.h>
#include <include/core/SkFont.h>
#include <include/core/SkPaint.h>
#include <include/core/SkPoint.h>
#include <include/core/SkRect.h>
#include <include/core/SkShader.h>

#include <algorithm>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace kirakara::show::host::detail {

struct HudMeasuredGlyph {
    SkFont font;
    SkGlyphID glyph{};
    float x{};
    float advance{};
};

struct HudTextLayout {
    std::vector<HudMeasuredGlyph> glyphs;
    float width{};
    float baseline{};
    float height{};
};

inline HudTextLayout layout_hud_text(
        skia::detail::FontResolver& resolver,
        const std::vector<std::wstring>& families,
        std::wstring_view text,
        float font_size,
        int weight,
        float letter_spacing = 0.0F,
        float max_width = -1.0F) {
    HudTextLayout out;
    if (text.empty() || font_size <= 0.0F) return out;

    static const std::vector<std::wstring> system_ui{L"sans-serif"};
    static const std::vector<std::wstring> bundled_ui{
        L"Noto Sans SC", L"Noto Sans CJK SC", L"PingFang SC", L"sans-serif"};
    const auto& defaults = resolver.private_fonts() ? bundled_ui : system_ui;
    const auto& effective_families = families.empty() ? defaults : families;
    const bool bold = weight >= 600;
    const auto& resolved = resolver.resolve(effective_families, bold);
    const SkFont primary_font = resolver.make_primary_font(resolved, font_size);
    const auto metrics = skia::detail::natural_metrics_from_font(primary_font, font_size);
    out.baseline = metrics.baseline;
    out.height = metrics.height;

    const std::string utf8 = skia::detail::wide_to_utf8(text);
    const auto codepoints = skia::detail::decode_utf8_codepoints(utf8);

    const auto make_glyph_entry = [&](SkUnichar cp) -> HudMeasuredGlyph {
        auto typeface = resolver.typeface_for_char(resolved, cp);
        const bool embolden = typeface
            && (resolver.needs_synthetic_bold(resolved, typeface)
                || (weight >= 800 && typeface->fontStyle().weight() < 800));
        SkFont font = resolver.make_font(typeface, font_size, embolden);
        const SkGlyphID glyph = typeface ? typeface->unicharToGlyph(cp) : 0;
        SkScalar adv = 0.0F;
        if (glyph != 0) {
            skia::detail::font_get_width(font, glyph, adv);
        } else {
            adv = font_size * 0.5F;
        }
        return HudMeasuredGlyph{std::move(font), glyph, 0.0F, adv};
    };

    const float half_spacing = letter_spacing * 0.5F;
    float cursor_x = 0.0F;
    for (const SkUnichar cp : codepoints) {
        if (skia::detail::is_default_ignorable(cp)) continue;
        auto entry = make_glyph_entry(cp);
        entry.x = cursor_x + half_spacing;
        cursor_x += entry.advance + letter_spacing;
        out.glyphs.push_back(std::move(entry));
    }
    out.width = cursor_x;

    if (max_width >= 0.0F && out.width > max_width && !out.glyphs.empty()) {
        auto ellipsis = make_glyph_entry(static_cast<SkUnichar>(0x2026));
        const float ellipsis_w = ellipsis.advance + letter_spacing;
        const float limit = std::max(0.0F, max_width - ellipsis_w);

        std::size_t keep = 0;
        float kept_w = 0.0F;
        while (keep < out.glyphs.size()) {
            const float next_w = kept_w + out.glyphs[keep].advance + letter_spacing;
            if (next_w > limit) break;
            kept_w = next_w;
            ++keep;
        }
        out.glyphs.resize(keep);
        if (ellipsis_w <= max_width) {
            ellipsis.x = kept_w + half_spacing;
            out.glyphs.push_back(std::move(ellipsis));
            out.width = kept_w + ellipsis_w;
        } else {
            out.width = kept_w;
        }
    }

    return out;
}

inline void draw_hud_text_layout(
        SkCanvas* canvas,
        const HudTextLayout& layout,
        float x,
        float top_y,
        const SkPaint& paint) {
    if (!canvas || layout.glyphs.empty()) return;
    const float baseline_y = top_y + layout.baseline;
    for (const auto& g : layout.glyphs) {
        if (g.glyph == 0) continue;
        skia::detail::canvas_draw_single_glyph(
            canvas,
            g.glyph,
            SkPoint{x + g.x, baseline_y},
            SkPoint{0.0F, 0.0F},
            g.font,
            paint);
    }
}

inline void draw_hud_text_in_rect(
        SkCanvas* canvas,
        skia::detail::FontResolver& resolver,
        const std::vector<std::wstring>& families,
        std::wstring_view text,
        float font_size,
        const SkRect& rect,
        SkColor color,
        int weight = 400,
        bool centered = false) {
    if (!canvas || text.empty() || rect.isEmpty()) return;
    const auto layout = layout_hud_text(
        resolver, families, text, font_size, weight, 0.0F, rect.width());
    if (layout.glyphs.empty()) return;

    SkAutoCanvasRestore guard(canvas, true);
    canvas->clipRect(rect, true);

    SkPaint paint;
    paint.setAntiAlias(true);
    paint.setColor(color);

    const float draw_x = centered
        ? rect.left() + (rect.width() - layout.width) * 0.5F
        : rect.left();
    const float draw_y = centered
        ? rect.top() + (rect.height() - layout.height) * 0.5F
        : rect.top();
    draw_hud_text_layout(canvas, layout, draw_x, draw_y, paint);
}

}
