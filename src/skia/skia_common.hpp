#pragma once

#include "kirakara/show/renderer.hpp"
#include "kirakara/show/render_style.hpp"
#include "kirakara/show/types.hpp"
#include "font_mgr.hpp"
#include "font_resolver.hpp"
#include "skia_compat.hpp"

#include <include/core/SkCanvas.h>
#include <include/core/SkColor.h>
#include <include/core/SkFont.h>
#include <include/core/SkFontMetrics.h>
#include <include/core/SkImageInfo.h>
#include <include/core/SkPaint.h>
#include <include/core/SkPath.h>
#include <include/core/SkPathBuilder.h>
#include <include/core/SkPoint.h>
#include <include/core/SkRect.h>
#include <include/core/SkSurface.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace kirakara::show::skia::detail {

inline constexpr float kDesignWidth = 1280.0F;
inline constexpr float kDesignHeight = 720.0F;

constexpr float skia_fake_bold_stroke(float size) noexcept {
    constexpr float small_scale = 1.0F / 24.0F;
    constexpr float large_scale = 1.0F / 32.0F;
    if (size <= 9.0F) return size * small_scale;
    if (size >= 36.0F) return size * large_scale;
    const float t = (size - 9.0F) / (36.0F - 9.0F);
    return size * (small_scale + (large_scale - small_scale) * t);
}

inline bool is_default_ignorable(SkUnichar cp) noexcept {
    if (cp >= 0xFE00 && cp <= 0xFE0F) return true;
    if (cp >= 0xE0100 && cp <= 0xE01EF) return true;
    if (cp >= 0x200B && cp <= 0x200F) return true;
    if (cp >= 0x2060 && cp <= 0x2064) return true;
    return cp == 0xFEFF || cp == 0x00AD;
}

inline void append_utf8_codepoint(std::string& out, std::uint32_t cp) {
    if (cp > 0x10FFFFU || (cp >= 0xD800U && cp <= 0xDFFFU)) {
        cp = 0xFFFDU;
    }
    if (cp <= 0x7FU) {
        out.push_back(static_cast<char>(cp));
    } else if (cp <= 0x7FFU) {
        out.push_back(static_cast<char>(0xC0U | (cp >> 6U)));
        out.push_back(static_cast<char>(0x80U | (cp & 0x3FU)));
    } else if (cp <= 0xFFFFU) {
        out.push_back(static_cast<char>(0xE0U | (cp >> 12U)));
        out.push_back(static_cast<char>(0x80U | ((cp >> 6U) & 0x3FU)));
        out.push_back(static_cast<char>(0x80U | (cp & 0x3FU)));
    } else {
        out.push_back(static_cast<char>(0xF0U | (cp >> 18U)));
        out.push_back(static_cast<char>(0x80U | ((cp >> 12U) & 0x3FU)));
        out.push_back(static_cast<char>(0x80U | ((cp >> 6U) & 0x3FU)));
        out.push_back(static_cast<char>(0x80U | (cp & 0x3FU)));
    }
}

inline std::string wide_to_utf8(std::wstring_view value) {
    std::string out;
    out.reserve(value.size() * 2U);
    if constexpr (sizeof(wchar_t) == 2) {
        for (std::size_t i = 0; i < value.size(); ++i) {
            const auto unit = static_cast<std::uint16_t>(value[i]);
            if (unit >= 0xD800U && unit <= 0xDBFFU) {
                if (i + 1 < value.size()) {
                    const auto low = static_cast<std::uint16_t>(value[i + 1]);
                    if (low >= 0xDC00U && low <= 0xDFFFU) {
                        const std::uint32_t cp = 0x10000U
                            + ((static_cast<std::uint32_t>(unit - 0xD800U) << 10U)
                                | static_cast<std::uint32_t>(low - 0xDC00U));
                        append_utf8_codepoint(out, cp);
                        ++i;
                        continue;
                    }
                }
                append_utf8_codepoint(out, 0xFFFDU);
            } else if (unit >= 0xDC00U && unit <= 0xDFFFU) {
                append_utf8_codepoint(out, 0xFFFDU);
            } else {
                append_utf8_codepoint(out, unit);
            }
        }
    } else {
        for (const wchar_t ch : value) {
            append_utf8_codepoint(out, static_cast<std::uint32_t>(ch));
        }
    }
    return out;
}

inline std::vector<std::string> utf8_chars(std::string_view text) {
    std::vector<std::string> result;
    for (std::size_t i = 0; i < text.size();) {
        const auto lead = static_cast<unsigned char>(text[i]);
        const std::size_t count = (lead & 0x80U) == 0 ? 1
            : (lead & 0xE0U) == 0xC0U ? 2
            : (lead & 0xF0U) == 0xE0U ? 3 : 4;
        const auto safe = std::min(count, text.size() - i);
        result.emplace_back(text.substr(i, safe));
        i += safe;
    }
    return result;
}

inline std::vector<SkUnichar> decode_utf8_codepoints(std::string_view text) {
    std::vector<SkUnichar> result;
    result.reserve(text.size());
    for (std::size_t i = 0; i < text.size();) {
        const auto b0 = static_cast<unsigned char>(text[i]);
        if ((b0 & 0x80U) == 0) {
            result.push_back(static_cast<SkUnichar>(b0));
            ++i;
        } else if ((b0 & 0xE0U) == 0xC0U && i + 1 < text.size()) {
            const auto b1 = static_cast<unsigned char>(text[i + 1]);
            if ((b1 & 0xC0U) == 0x80U) {
                const auto cp = static_cast<std::uint32_t>(
                    ((b0 & 0x1FU) << 6U) | (b1 & 0x3FU));
                result.push_back(cp >= 0x80U ? static_cast<SkUnichar>(cp) : 0xFFFD);
                i += 2;
            } else {
                result.push_back(0xFFFD);
                ++i;
            }
        } else if ((b0 & 0xF0U) == 0xE0U && i + 2 < text.size()) {
            const auto b1 = static_cast<unsigned char>(text[i + 1]);
            const auto b2 = static_cast<unsigned char>(text[i + 2]);
            if ((b1 & 0xC0U) == 0x80U && (b2 & 0xC0U) == 0x80U) {
                const auto cp = static_cast<std::uint32_t>(
                    ((b0 & 0x0FU) << 12U) | ((b1 & 0x3FU) << 6U) | (b2 & 0x3FU));
                const bool valid = cp >= 0x800U && !(cp >= 0xD800U && cp <= 0xDFFFU);
                result.push_back(valid ? static_cast<SkUnichar>(cp) : 0xFFFD);
                i += 3;
            } else {
                result.push_back(0xFFFD);
                ++i;
            }
        } else if ((b0 & 0xF8U) == 0xF0U && i + 3 < text.size()) {
            const auto b1 = static_cast<unsigned char>(text[i + 1]);
            const auto b2 = static_cast<unsigned char>(text[i + 2]);
            const auto b3 = static_cast<unsigned char>(text[i + 3]);
            if ((b1 & 0xC0U) == 0x80U && (b2 & 0xC0U) == 0x80U
                    && (b3 & 0xC0U) == 0x80U) {
                const auto cp = static_cast<std::uint32_t>(
                    ((b0 & 0x07U) << 18U) | ((b1 & 0x3FU) << 12U)
                    | ((b2 & 0x3FU) << 6U) | (b3 & 0x3FU));
                const bool valid = cp >= 0x10000U && cp <= 0x10FFFFU;
                result.push_back(valid ? static_cast<SkUnichar>(cp) : 0xFFFD);
                i += 4;
            } else {
                result.push_back(0xFFFD);
                ++i;
            }
        } else {
            result.push_back(0xFFFD);
            ++i;
        }
    }
    return result;
}

inline SkColor sk_color_from_packed(PackedColor value, float opacity = 1.0F) noexcept {
    const auto r = static_cast<U8CPU>(value & 0xFFU);
    const auto g = static_cast<U8CPU>((value >> 8U) & 0xFFU);
    const auto b = static_cast<U8CPU>((value >> 16U) & 0xFFU);
    const auto a = static_cast<U8CPU>(
        std::lround(std::clamp(opacity, 0.0F, 1.0F) * 255.0F));
    return SkColorSetARGB(a, r, g, b);
}

inline SkColor sk_color_from_color(const Color& value, float opacity = 1.0F) noexcept {
    const auto to_byte = [](float channel) noexcept {
        return static_cast<U8CPU>(
            std::lround(std::clamp(channel, 0.0F, 1.0F) * 255.0F));
    };
    return SkColorSetARGB(
        to_byte(value.a * opacity),
        to_byte(value.r),
        to_byte(value.g),
        to_byte(value.b));
}

struct LineMetrics {
    float baseline{};
    float height{};
};

inline LineMetrics natural_metrics_from_font(const SkFont& font,
        float fallback_size) noexcept {
    SkFontMetrics metrics{};
    font.getMetrics(&metrics);
    const float ascent = std::max(0.0F, -metrics.fAscent);
    const float descent = std::max(0.0F, metrics.fDescent);
    const float leading = std::max(0.0F, metrics.fLeading);
    const float height = ascent + descent + leading;
    if (height > 0.0F && ascent > 0.0F) {
        return {ascent, height};
    }
    return {fallback_size * 0.88F, fallback_size};
}

struct DesignTransform {
    float scale{1.0F};
    float offset_x{};
    float offset_y{};
};

inline DesignTransform compute_design_transform(float width, float height) noexcept {
    const float w = std::max(1.0F, width);
    const float h = std::max(1.0F, height);
    const float scale = std::min(w / kDesignWidth, h / kDesignHeight);
    return {
        scale,
        (w - kDesignWidth * scale) * 0.5F,
        (h - kDesignHeight * scale) * 0.5F,
    };
}

struct AttachedTarget {
    SkCanvas* external_canvas{};
    sk_sp<SkSurface> wrapped_surface;
    float width{};
    float height{};
    float dpi_scale{1.0F};
    bool explicit_logical_size{};
    bool hardware_accelerated{};

    void clear() noexcept {
        external_canvas = nullptr;
        wrapped_surface.reset();
        width = 0.0F;
        height = 0.0F;
        dpi_scale = 1.0F;
        explicit_logical_size = false;
        hardware_accelerated = false;
    }

    [[nodiscard]] SkCanvas* canvas() const noexcept {
        return wrapped_surface ? wrapped_surface->getCanvas() : external_canvas;
    }

    [[nodiscard]] bool valid() const noexcept {
        return canvas() != nullptr;
    }

    [[nodiscard]] DesignTransform apply_design_transform(SkCanvas* target_canvas) const {
        if (!explicit_logical_size && external_canvas != nullptr) {
            target_canvas->resetMatrix();
        }
        const auto transform = compute_design_transform(width, height);
        target_canvas->translate(transform.offset_x, transform.offset_y);
        target_canvas->scale(transform.scale, transform.scale);
        return transform;
    }

    [[nodiscard]] bool attach_pixel_buffer(void* pixels, std::uint32_t pixel_width,
            std::uint32_t pixel_height, std::size_t row_bytes, bool bgra,
            float target_dpi_scale) {
        if (!pixels || pixel_width == 0 || pixel_height == 0) return false;
        if (pixel_width > static_cast<std::uint32_t>(std::numeric_limits<int>::max())
                || pixel_height > static_cast<std::uint32_t>(std::numeric_limits<int>::max())) {
            return false;
        }
        const std::size_t min_row_bytes = static_cast<std::size_t>(pixel_width) * 4U;
        if (min_row_bytes / 4U != static_cast<std::size_t>(pixel_width)) return false;
        const std::size_t stride = row_bytes == 0 ? min_row_bytes : row_bytes;
        if (stride < min_row_bytes) return false;

        const float resolved_dpi = target_dpi_scale > 0.0F && std::isfinite(target_dpi_scale)
            ? target_dpi_scale : 1.0F;
        const auto info = SkImageInfo::Make(
            static_cast<int>(pixel_width),
            static_cast<int>(pixel_height),
            bgra ? kBGRA_8888_SkColorType : kRGBA_8888_SkColorType,
            kPremul_SkAlphaType);
        auto next_surface = SkSurfaces::WrapPixels(info, pixels, stride);
        if (!next_surface || !next_surface->getCanvas()) return false;

        external_canvas = nullptr;
        wrapped_surface = std::move(next_surface);
        width = static_cast<float>(pixel_width);
        height = static_cast<float>(pixel_height);
        dpi_scale = resolved_dpi;
        explicit_logical_size = false;
        hardware_accelerated = false;
        return true;
    }

    [[nodiscard]] bool attach(const NativeRenderTarget& target) {
        if (!target.handle) return false;
        const float resolved_dpi = target.dpi_scale > 0.0F && std::isfinite(target.dpi_scale)
            ? target.dpi_scale : 1.0F;

        if (target.kind == RenderTargetKind::skia_canvas) {
            auto* next_canvas = static_cast<SkCanvas*>(target.handle);
            const bool has_explicit = target.width > 0 && target.height > 0;
            const auto base = next_canvas->getBaseLayerSize();
            const float next_w = has_explicit
                ? static_cast<float>(target.width)
                : static_cast<float>(base.width());
            const float next_h = has_explicit
                ? static_cast<float>(target.height)
                : static_cast<float>(base.height());
            if (next_w <= 0.0F || next_h <= 0.0F) return false;

            wrapped_surface.reset();
            external_canvas = next_canvas;
            width = next_w;
            height = next_h;
            dpi_scale = resolved_dpi;
            explicit_logical_size = has_explicit;
            hardware_accelerated = canvas_is_hardware_accelerated(next_canvas);
            return true;
        }

        if (target.kind == RenderTargetKind::rgba8_buffer) {
            return attach_pixel_buffer(
                target.handle, target.width, target.height, 0, false, resolved_dpi);
        }

        return false;
    }
};

struct OutlinePart {
    SkPath path;
    float synthetic_stroke{};
    mutable std::unordered_map<int, SkPath> widened_stroke_cache;
    mutable SkPath synthetic_ink_cache;
    mutable bool has_synthetic_ink{};
};

struct FallbackGlyphRun {
    SkFont font;
    SkGlyphID glyph{};
    float x{};
    float baseline_y{};
};

struct CachedGlyphShape {
    std::vector<OutlinePart> parts;
    std::vector<FallbackGlyphRun> fallback_runs;
    SkRect bounds{SkRect::MakeEmpty()};
    bool has_bounds{};
    float advance{1.0F};
};

inline void join_bounds(SkRect& acc, bool& has_acc, const SkRect& rect) noexcept {
    if (rect.isEmpty()) return;
    if (!has_acc) {
        acc = rect;
        has_acc = true;
    } else {
        acc.join(rect);
    }
}

inline CachedGlyphShape build_glyph_shape(
        const FontResolver& resolver,
        const ResolvedFont& font_state,
        std::string_view text,
        float size,
        float baseline) {
    CachedGlyphShape shape;
    if (text.empty()) return shape;

    const auto codepoints = decode_utf8_codepoints(text);
    const float synth_width = skia_fake_bold_stroke(size);

    SkPathBuilder plain_builder;
    SkPathBuilder bold_builder;
    bool has_plain_path = false;
    bool has_bold_path = false;
    SkRect union_bounds = SkRect::MakeEmpty();
    bool has_any_bounds = false;

    const auto append_glyph = [&](const sk_sp<SkTypeface>& typeface, SkGlyphID glyph,
            float gx, float gy) {
        if (!typeface) return;
        const bool needs_synth = resolver.needs_synthetic_bold(font_state, typeface);
        const SkFont outline_font = resolver.make_font(typeface, size, false);

        SkPath glyph_path;
        if (font_get_path(outline_font, glyph, glyph_path)) {
            if (!glyph_path.isEmpty()) {
                SkPathBuilder moved;
                moved.addPath(glyph_path, gx, gy);
                const SkPath positioned = moved.detach();
                SkRect tight = positioned.computeTightBounds();
                if (needs_synth && synth_width > 0.0F) {
                    tight.outset(synth_width * 0.5F, synth_width * 0.5F);
                    bold_builder.addPath(positioned);
                    has_bold_path = true;
                } else {
                    plain_builder.addPath(positioned);
                    has_plain_path = true;
                }
                join_bounds(union_bounds, has_any_bounds, tight);
            }
        } else if (glyph != 0) {
            const SkFont bitmap_font = resolver.make_font(typeface, size, needs_synth);
            SkScalar dummy_adv = 0.0F;
            SkRect glyph_bounds = SkRect::MakeEmpty();
            font_get_width_bounds(bitmap_font, glyph, dummy_adv, glyph_bounds);
            shape.fallback_runs.push_back(FallbackGlyphRun{
                bitmap_font,
                glyph,
                gx,
                gy,
            });
            if (!glyph_bounds.isEmpty()) {
                glyph_bounds.offset(gx, gy);
                join_bounds(union_bounds, has_any_bounds, glyph_bounds);
            }
        }
    };

    float total_advance = 0.0F;
    bool used_shaper = false;
    if (codepoints.size() > 1) {
        const sk_sp<SkTypeface> primary = !font_state.typefaces.empty()
            ? font_state.typefaces.front() : nullptr;
        const auto shaped = shape_cluster_macos(text, primary, size);
        if (shaped.ok) {
            used_shaper = true;
            total_advance = shaped.total_advance;
            for (const auto& item : shaped.glyphs) {
                append_glyph(item.typeface, item.glyph, item.x, baseline + item.y);
            }
        }
    }

    if (!used_shaper) {
        float cursor_x = 0.0F;
        for (const SkUnichar cp : codepoints) {
            if (is_default_ignorable(cp)) continue;
            const auto typeface = resolver.typeface_for_char(font_state, cp);
            if (!typeface) {
                cursor_x += size;
                continue;
            }
            const SkGlyphID glyph = typeface->unicharToGlyph(cp);
            const SkFont metric_font = resolver.make_font(typeface, size, false);
            SkScalar adv = 0.0F;
            font_get_width(metric_font, glyph, adv);
            append_glyph(typeface, glyph, cursor_x, baseline);
            cursor_x += adv;
        }
        total_advance = cursor_x;
    }

    if (has_plain_path) {
        OutlinePart part;
        part.path = plain_builder.detach();
        part.synthetic_stroke = 0.0F;
        shape.parts.push_back(std::move(part));
    }
    if (has_bold_path) {
        OutlinePart part;
        part.path = bold_builder.detach();
        part.synthetic_stroke = synth_width;
        shape.parts.push_back(std::move(part));
    }

    shape.bounds = union_bounds;
    shape.has_bounds = has_any_bounds;
    shape.advance = std::max(1.0F, total_advance);
    return shape;
}

inline void draw_glyph_shape(SkCanvas* canvas, const CachedGlyphShape& shape,
        float x, float y, PackedColor fill, PackedColor stroke,
        float stroke_pen_width, float opacity) {
    if (!shape.parts.empty()) {
        SkAutoCanvasRestore guard(canvas, true);
        canvas->translate(x, y);

        if (stroke_pen_width > 0.0F) {
            SkPaint fill_stroke_paint;
            fill_stroke_paint.setAntiAlias(true);
            fill_stroke_paint.setStyle(SkPaint::kFill_Style);
            fill_stroke_paint.setColor(sk_color_from_packed(stroke, opacity));

            for (const auto& part : shape.parts) {
                const float total_pen = stroke_pen_width + part.synthetic_stroke;
                const int key = static_cast<int>(std::lround(total_pen * 20.0F));
                auto it = part.widened_stroke_cache.find(key);
                if (it == part.widened_stroke_cache.end()) {
                    SkPaint stroker;
                    stroker.setStyle(SkPaint::kStroke_Style);
                    stroker.setStrokeJoin(SkPaint::kRound_Join);
                    stroker.setStrokeCap(SkPaint::kRound_Cap);
                    stroker.setStrokeWidth(total_pen);
                    SkPath widened;
                    if (widen_stroke_path(part.path, stroker, widened)) {
                        if (part.widened_stroke_cache.size() >= 8) {
                            part.widened_stroke_cache.clear();
                        }
                        it = part.widened_stroke_cache.emplace(key, std::move(widened)).first;
                    }
                }
                if (it != part.widened_stroke_cache.end()) {
                    canvas->drawPath(it->second, fill_stroke_paint);
                } else {
                    SkPaint direct_stroke;
                    direct_stroke.setAntiAlias(true);
                    direct_stroke.setStyle(SkPaint::kStroke_Style);
                    direct_stroke.setStrokeJoin(SkPaint::kRound_Join);
                    direct_stroke.setStrokeCap(SkPaint::kRound_Cap);
                    direct_stroke.setStrokeWidth(total_pen);
                    direct_stroke.setColor(sk_color_from_packed(stroke, opacity));
                    canvas->drawPath(part.path, direct_stroke);
                }
            }
        }

        SkPaint fill_paint;
        fill_paint.setAntiAlias(true);
        fill_paint.setStyle(SkPaint::kFill_Style);
        fill_paint.setColor(sk_color_from_packed(fill, opacity));

        for (const auto& part : shape.parts) {
            canvas->drawPath(part.path, fill_paint);
            if (part.synthetic_stroke > 0.0F) {
                if (!part.has_synthetic_ink) {
                    SkPaint stroker;
                    stroker.setStyle(SkPaint::kStroke_Style);
                    stroker.setStrokeJoin(SkPaint::kRound_Join);
                    stroker.setStrokeCap(SkPaint::kRound_Cap);
                    stroker.setStrokeWidth(part.synthetic_stroke);
                    if (widen_stroke_path(part.path, stroker, part.synthetic_ink_cache)) {
                        part.has_synthetic_ink = true;
                    }
                }
                if (part.has_synthetic_ink) {
                    canvas->drawPath(part.synthetic_ink_cache, fill_paint);
                } else {
                    SkPaint synth_paint;
                    synth_paint.setAntiAlias(true);
                    synth_paint.setStyle(SkPaint::kStroke_Style);
                    synth_paint.setStrokeJoin(SkPaint::kRound_Join);
                    synth_paint.setStrokeCap(SkPaint::kRound_Cap);
                    synth_paint.setStrokeWidth(part.synthetic_stroke);
                    synth_paint.setColor(sk_color_from_packed(fill, opacity));
                    canvas->drawPath(part.path, synth_paint);
                }
            }
        }
    }

    if (!shape.fallback_runs.empty()) {
        SkPaint fallback_paint;
        fallback_paint.setAntiAlias(true);
        fallback_paint.setColor(sk_color_from_packed(fill, opacity));
        for (const auto& run : shape.fallback_runs) {
            canvas_draw_single_glyph(
                canvas, run.glyph, SkPoint{run.x, run.baseline_y},
                SkPoint{x, y}, run.font, fallback_paint);
        }
    }
}

}
