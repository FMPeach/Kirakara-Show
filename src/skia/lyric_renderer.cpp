#include "kirakara/show/skia/lyric_renderer.hpp"
#include "kirakara/show/timeline.hpp"
#include "font_platform.hpp"
#include "font_resolver.hpp"
#include "skia_common.hpp"
#include "skia_compat.hpp"

#include <include/core/SkBlendMode.h>
#include <include/core/SkCanvas.h>
#include <include/core/SkColor.h>
#include <include/core/SkData.h>
#include <include/core/SkFont.h>
#include <include/core/SkImage.h>
#include <include/core/SkPaint.h>
#include <include/core/SkPath.h>
#include <include/core/SkPathBuilder.h>
#include <include/core/SkPoint.h>
#include <include/core/SkRect.h>
#include <include/core/SkSamplingOptions.h>
#include <include/core/SkShader.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace kirakara::show::skia {
namespace {

constexpr float kMainLineHeight = 1.2F;
constexpr float kRubyLineHeight = 1.1F;
constexpr float kRoleSplitOffset = 0.04F;
constexpr float kRoleFeather = 1.0F;

float native_text_stroke_width(float visual_radius) noexcept {
    return visual_radius * 2.0F;
}

float native_ruby_font_size(float css_size) noexcept {
    return css_size;
}

std::wstring trimmed_wide(std::wstring_view value) {
    const auto first = value.find_first_not_of(L" \t\r\n");
    if (first == std::wstring_view::npos) return {};
    return std::wstring{value.substr(first,
        value.find_last_not_of(L" \t\r\n") - first + 1)};
}

TextPaint global_paint(const RenderStyle& style) {
    return {
        style.before,
        style.after,
        style.stroke_before,
        style.stroke_after,
        style.stroke_width,
    };
}

TextPaint role_paint(const std::string& role, const RenderStyle& style) {
    if (!style.role_colors || role.empty()) return global_paint(style);

    const auto it = style.character_profiles.find(role);
    if (it != style.character_profiles.end()) {
        const auto& p = it->second;
        return {
            p.color_before ? p.color_before : style.before,
            p.color_after ? p.color_after : style.after,
            p.stroke_before ? p.stroke_before : style.stroke_before,
            p.stroke_after ? p.stroke_after : style.stroke_after,
            p.stroke_width > 0.0F ? p.stroke_width : style.stroke_width,
        };
    }

    const auto c = palette_color(role);
    return {
        style.before,
        c,
        c,
        style.stroke_after,
        style.stroke_width,
    };
}

std::string role_key(std::span<const std::string> roles) {
    std::string result;
    for (const auto& role : roles) {
        if (!result.empty()) result.push_back('+');
        result += role;
    }
    return result;
}

std::size_t sample_bytes_digest(std::span<const std::uint8_t> data) noexcept {
    std::size_t h = 1469598103934665603ULL ^ data.size();
    const auto mix = [&](std::size_t start, std::size_t count) noexcept {
        const std::size_t end = std::min(data.size(), start + count);
        for (std::size_t i = start; i < end; ++i) {
            h ^= static_cast<std::size_t>(data[i]);
            h *= 1099511628211ULL;
        }
    };
    if (data.size() <= 64) {
        mix(0, data.size());
    } else {
        mix(0, 16);
        mix(data.size() / 2 - 8, 16);
        mix(data.size() - 16, 16);
    }
    return h;
}

struct TextKey {
    std::uint64_t font_id{};
    int size_q{};
    bool bold{};
    std::string text;

    bool operator==(const TextKey& other) const noexcept {
        return font_id == other.font_id && size_q == other.size_q
            && bold == other.bold && text == other.text;
    }
};

struct TextKeyHash {
    std::size_t operator()(const TextKey& k) const noexcept {
        std::size_t h = std::hash<std::uint64_t>{}(k.font_id);
        h ^= std::hash<int>{}(k.size_q) + 0x9e3779b9 + (h << 6) + (h >> 2);
        h ^= std::hash<bool>{}(k.bold) + 0x9e3779b9 + (h << 6) + (h >> 2);
        h ^= std::hash<std::string>{}(k.text) + 0x9e3779b9 + (h << 6) + (h >> 2);
        return h;
    }
};

struct LineMetricsKey {
    std::uint64_t font_id{};
    int size_q{};
    int line_height_q{};
    bool bold{};

    bool operator==(const LineMetricsKey& other) const noexcept {
        return font_id == other.font_id && size_q == other.size_q
            && line_height_q == other.line_height_q && bold == other.bold;
    }
};

struct LineMetricsKeyHash {
    std::size_t operator()(const LineMetricsKey& k) const noexcept {
        std::size_t h = std::hash<std::uint64_t>{}(k.font_id);
        h ^= std::hash<int>{}(k.size_q) + 0x9e3779b9 + (h << 6) + (h >> 2);
        h ^= std::hash<int>{}(k.line_height_q) + 0x9e3779b9 + (h << 6) + (h >> 2);
        h ^= std::hash<bool>{}(k.bold) + 0x9e3779b9 + (h << 6) + (h >> 2);
        return h;
    }
};

struct CachedImageEntry {
    sk_sp<SkImage> image;
    const std::uint8_t* ptr{};
    std::size_t byte_size{};
    std::size_t sample_digest{};
};

struct RoleLabelElement {
    bool is_image{};
    sk_sp<SkImage> image;
    std::string text;
    PackedColor fill{};
    PackedColor stroke{};
    float size{};
    float spacing{};
    float width{};
    float margin_left{};
    float margin_right{};
    float offset_y{};
    float trailing_gap{};
};

struct RoleLabelLayout {
    std::vector<RoleLabelElement> items;
    float total_width{};
};

}

struct LyricRenderer::Impl {
    detail::FontResolver font_resolver;
    detail::AttachedTarget target;
    bool initialized{};
    std::wstring font_family{L"MotoyaLMaru W3 Mono"};
    std::vector<std::wstring> font_families{font_family};
    std::array<const detail::ResolvedFont*, 2> font_states{};
    std::unordered_map<LineMetricsKey, detail::LineMetrics, LineMetricsKeyHash> line_metrics_cache;
    std::unordered_map<TextKey, float, TextKeyHash> advance_cache;
    std::unordered_map<TextKey, detail::CachedGlyphShape, TextKeyHash> shape_cache;
    std::unordered_map<std::string, detail::CachedGlyphShape> token_shape_cache;
    std::unordered_map<std::wstring, sk_sp<SkImage>> role_image_path_cache;
    std::unordered_map<std::string, CachedImageEntry> role_image_data_cache;

    static constexpr std::size_t kMaxAdvanceCache = 8192;
    static constexpr std::size_t kMaxShapeCache = 4096;
    static constexpr std::size_t kMaxTokenShapeCache = 2048;
    static constexpr std::size_t kMaxRoleImageCache = 128;

    bool initialize(const FontCollection& fonts = {}) {
        if (initialized) return true;
        if (!font_resolver.initialize(nullptr, fonts)) return false;
        initialized = true;
        return true;
    }

    void shutdown() {
        target.clear();
        clear_text_caches();
        role_image_path_cache.clear();
        role_image_data_cache.clear();
        font_resolver.reset();
        initialized = false;
    }

    void clear_text_caches() {
        font_states = {};
        line_metrics_cache.clear();
        advance_cache.clear();
        shape_cache.clear();
        token_shape_cache.clear();
    }

    void set_font_family(std::wstring value) {
        value = trimmed_wide(value);
        if (value.empty()) return;
        if (font_families.size() == 1 && font_families.front() == value) return;
        font_family = value;
        font_families = {std::move(value)};
        clear_text_caches();
    }

    void set_font_families(std::vector<std::wstring> values) {
        std::vector<std::wstring> filtered;
        filtered.reserve(values.size());
        for (const auto& entry : values) {
            auto clean = trimmed_wide(entry);
            if (!clean.empty()) filtered.push_back(std::move(clean));
        }
        if (filtered.empty()) return;
        if (font_families == filtered) return;
        font_family = filtered.front();
        font_families = std::move(filtered);
        clear_text_caches();
    }

    const detail::ResolvedFont& font_state(bool bold) {
        if (!initialized) {
            static_cast<void>(initialize());
        }
        auto*& state = font_states[bold ? 1 : 0];
        if (!state) state = &font_resolver.resolve(font_families, bold);
        return *state;
    }

    detail::LineMetrics natural_line_metrics(float size, bool bold) {
        const auto& state = font_state(bold);
        const LineMetricsKey key{
            state.id,
            static_cast<int>(std::lround(size * 100.0F)),
            0,
            bold,
        };
        if (const auto found = line_metrics_cache.find(key);
                found != line_metrics_cache.end()) {
            return found->second;
        }
        const SkFont font = font_resolver.make_primary_font(state, size);
        const auto result = detail::natural_metrics_from_font(font, size);
        line_metrics_cache.emplace(key, result);
        return result;
    }

    detail::LineMetrics css_line_metrics(float size, bool bold, float line_height) {
        const auto& state = font_state(bold);
        const LineMetricsKey key{
            state.id,
            static_cast<int>(std::lround(size * 100.0F)),
            static_cast<int>(std::lround(line_height * 100.0F)),
            bold,
        };
        if (const auto found = line_metrics_cache.find(key);
                found != line_metrics_cache.end()) {
            return found->second;
        }
        const auto natural = natural_line_metrics(size, bold);
        const float css_height = size * line_height;
        const float half_leading = (css_height - natural.height) * 0.5F;
        const detail::LineMetrics result{natural.baseline + half_leading, css_height};
        line_metrics_cache.emplace(key, result);
        return result;
    }

    float baseline_offset(float size, bool bold) {
        return natural_line_metrics(size, bold).baseline;
    }

    float layout_top_from_css_line_top(float top, float size, bool bold,
            float line_height) {
        return top + css_line_metrics(size, bold, line_height).baseline
            - baseline_offset(size, bold);
    }

    float measure(std::string_view text, float size, bool bold) {
        if (text.empty()) return 1.0F;
        const auto& state = font_state(bold);
        TextKey key{
            state.id,
            static_cast<int>(std::lround(size * 100.0F)),
            bold,
            std::string{text},
        };
        if (const auto found = advance_cache.find(key);
                found != advance_cache.end()) {
            return found->second;
        }

        const auto codepoints = detail::decode_utf8_codepoints(text);
        float total = 0.0F;
        bool used_shaper = false;
        if (codepoints.size() > 1) {
            const sk_sp<SkTypeface> primary = !state.typefaces.empty()
                ? state.typefaces.front() : nullptr;
            const auto shaped = detail::shape_cluster(text, primary, size);
            if (shaped.ok) {
                total = shaped.total_advance;
                used_shaper = true;
            }
        }
        if (!used_shaper) {
            for (const SkUnichar cp : codepoints) {
                if (detail::is_default_ignorable(cp)) continue;
                const auto typeface = font_resolver.typeface_for_char(state, cp);
                if (!typeface) {
                    total += size;
                    continue;
                }
                const SkFont font = font_resolver.make_font(typeface, size, false);
                const SkGlyphID glyph = typeface->unicharToGlyph(cp);
                SkScalar adv = 0.0F;
                detail::font_get_width(font, glyph, adv);
                total += adv;
            }
        }
        const float result = std::max(1.0F, total);
        if (advance_cache.size() >= kMaxAdvanceCache) {
            advance_cache.clear();
        }
        advance_cache.emplace(std::move(key), result);
        return result;
    }

    float measure_track(const RubyTrack& track, const RenderStyle& style, bool lower) {
        if (track.text.empty()) return 0.0F;
        const float font_size = native_ruby_font_size(
            lower ? style.ruby2_size : style.ruby_size);
        const float letter_spacing = lower
            ? style.ruby2_letter_spacing : style.ruby_letter_spacing;
        const bool bold = lower ? style.ruby2_bold : false;
        const auto chars = detail::utf8_chars(track.text);
        float width = 0.0F;
        for (const auto& ch : chars) {
            width += measure(ch, font_size, bold);
        }
        if (chars.size() > 1) {
            width += static_cast<float>(chars.size() - 1) * letter_spacing;
        }
        return width;
    }

    const detail::CachedGlyphShape* glyph_shape(std::string_view text, float size,
            bool bold) {
        const auto& state = font_state(bold);
        TextKey key{
            state.id,
            static_cast<int>(std::lround(size * 100.0F)),
            bold,
            std::string{text},
        };
        if (const auto found = shape_cache.find(key); found != shape_cache.end()) {
            return &found->second;
        }

        const float baseline = baseline_offset(size, bold);
        auto shape = detail::build_glyph_shape(
            font_resolver, state, text, size, baseline);
        if (shape_cache.size() >= kMaxShapeCache) {
            shape_cache.clear();
        }
        return &shape_cache.emplace(std::move(key), std::move(shape)).first->second;
    }

    const detail::CachedGlyphShape* token_shape(
            const std::vector<std::string>& chars,
            const std::vector<float>& widths,
            float letter_spacing,
            float size,
            bool bold) {
        if (chars.size() == 1) {
            return glyph_shape(chars[0], size, bold);
        }

        const auto& state = font_state(bold);
        std::string key = std::to_string(state.id) + "|tok|";
        for (const auto& ch : chars) {
            key += ch;
            key.push_back('|');
        }
        for (const float w : widths) {
            key += std::to_string(static_cast<int>(std::lround(w * 100.0F)));
            key.push_back(',');
        }
        key += std::to_string(static_cast<int>(std::lround(letter_spacing * 100.0F)));
        key.push_back('|');
        key += std::to_string(static_cast<int>(std::lround(size * 100.0F)));
        key += bold ? "|b" : "|n";

        if (const auto found = token_shape_cache.find(key);
                found != token_shape_cache.end()) {
            return &found->second;
        }

        detail::CachedGlyphShape combined;
        SkPathBuilder plain_builder;
        SkPathBuilder bold_builder;
        bool has_plain = false;
        bool has_bold = false;
        float synth_width = 0.0F;
        float dx = 0.0F;
        SkRect union_bounds = SkRect::MakeEmpty();
        bool has_any_bounds = false;

        for (std::size_t i = 0; i < chars.size(); ++i) {
            const auto* single = glyph_shape(chars[i], size, bold);
            if (single) {
                for (const auto& part : single->parts) {
                    if (part.synthetic_stroke > 0.0F) {
                        bold_builder.addPath(part.path, dx, 0.0F);
                        has_bold = true;
                        synth_width = part.synthetic_stroke;
                    } else {
                        plain_builder.addPath(part.path, dx, 0.0F);
                        has_plain = true;
                    }
                }
                for (auto run : single->fallback_runs) {
                    run.x += dx;
                    combined.fallback_runs.push_back(std::move(run));
                }
                if (single->has_bounds) {
                    SkRect shifted_bounds = single->bounds;
                    shifted_bounds.offset(dx, 0.0F);
                    detail::join_bounds(union_bounds, has_any_bounds, shifted_bounds);
                }
            }
            dx += widths[i];
            if (i + 1 < chars.size()) dx += letter_spacing;
        }

        if (has_plain) {
            detail::OutlinePart part;
            part.path = plain_builder.detach();
            part.synthetic_stroke = 0.0F;
            combined.parts.push_back(std::move(part));
        }
        if (has_bold) {
            detail::OutlinePart part;
            part.path = bold_builder.detach();
            part.synthetic_stroke = synth_width;
            combined.parts.push_back(std::move(part));
        }

        combined.bounds = union_bounds;
        combined.has_bounds = has_any_bounds;
        combined.advance = std::max(1.0F, dx);

        if (token_shape_cache.size() >= kMaxTokenShapeCache) {
            token_shape_cache.clear();
        }
        return &token_shape_cache.emplace(std::move(key), std::move(combined)).first->second;
    }

    sk_sp<SkImage> role_image_from_path(const std::wstring& path) {
        if (path.empty()) return nullptr;
        if (const auto found = role_image_path_cache.find(path);
                found != role_image_path_cache.end()) {
            return found->second;
        }
        const std::string utf8_path = detail::wide_to_utf8(path);
        auto data = SkData::MakeFromFileName(utf8_path.c_str());
        if (!data) return nullptr;
        auto image = detail::make_raster_mipmap_image(
            SkImages::DeferredFromEncodedData(std::move(data)));
        if (!image) return nullptr;
        if (role_image_path_cache.size() >= kMaxRoleImageCache) {
            role_image_path_cache.clear();
        }
        role_image_path_cache.emplace(path, image);
        return image;
    }

    sk_sp<SkImage> role_image_from_data(const std::string& role,
            std::span<const std::uint8_t> bytes) {
        if (bytes.empty()) return nullptr;
        const std::size_t digest = sample_bytes_digest(bytes);
        if (const auto found = role_image_data_cache.find(role);
                found != role_image_data_cache.end()
                && found->second.ptr == bytes.data()
                && found->second.byte_size == bytes.size()
                && found->second.sample_digest == digest) {
            return found->second.image;
        }
        auto data = SkData::MakeWithCopy(bytes.data(), bytes.size());
        auto image = detail::make_raster_mipmap_image(
            SkImages::DeferredFromEncodedData(std::move(data)));
        if (!image) return nullptr;
        if (role_image_data_cache.size() >= kMaxRoleImageCache) {
            role_image_data_cache.clear();
        }
        role_image_data_cache[role] = CachedImageEntry{
            image, bytes.data(), bytes.size(), digest};
        return image;
    }

    SkRect compute_reveal_rect(const detail::CachedGlyphShape* shape, float x, float y,
            float width, float size, float stroke_radius,
            float fallback_height_scale = 1.2F) const noexcept {
        if (!shape || !shape->has_bounds) {
            return SkRect::MakeLTRB(
                x, y, x + width, y + size * fallback_height_scale);
        }
        const float pad = stroke_radius > 0.0F ? stroke_radius + 1.0F : 1.0F;
        return SkRect::MakeLTRB(
            x + shape->bounds.fLeft - pad,
            y + shape->bounds.fTop - pad,
            x + shape->bounds.fRight + pad,
            y + shape->bounds.fBottom + pad);
    }

    SkRect draw_stroked(SkCanvas* canvas, std::string_view text, float x, float y,
            float width, float size, bool bold, PackedColor fill,
            PackedColor stroke, float stroke_radius, float opacity) {
        const auto* shape = glyph_shape(text, size, bold);
        const SkRect reveal = compute_reveal_rect(shape, x, y, width, size, stroke_radius);
        if (shape) {
            detail::draw_glyph_shape(
                canvas, *shape, x, y, fill, stroke,
                native_text_stroke_width(stroke_radius), opacity);
        }
        return reveal;
    }

    void draw_masked(SkCanvas* canvas, std::string_view text, float x, float y,
            float width, float size, bool bold, double progress,
            const RenderStyle& style, float opacity,
            std::optional<float> stroke_radius_override = std::nullopt,
            const TextPaint* paint_override = nullptr) {
        const auto paint = paint_override ? *paint_override : global_paint(style);
        const float base_stroke = stroke_radius_override.value_or(paint.stroke_width);
        const SkRect ink = draw_stroked(canvas, text, x, y, width, size, bold,
            paint.before, paint.stroke_before, base_stroke, opacity);
        const double clamped_progress = std::clamp(progress, 0.0, 1.0);
        if (clamped_progress <= 0.0) return;

        const float reveal = ink.fLeft
            + static_cast<float>(clamped_progress)
                * std::max(0.0F, ink.fRight - ink.fLeft);
        SkAutoCanvasRestore clip_guard(canvas, true);
        canvas->clipRect(SkRect::MakeLTRB(ink.fLeft, ink.fTop, reveal, ink.fBottom), true);
        const float after_stroke = base_stroke > 0.0F ? base_stroke + 0.5F : 0.0F;
        draw_stroked(canvas, text, x, y, width, size, bold,
            paint.after, paint.stroke_after, after_stroke, opacity);
    }

    template <typename DrawBandFn>
    void draw_multi_role_bands(SkCanvas* canvas, const SkRect& bounds,
            float em_top, float em_bottom, std::span<const std::string> roles,
            DrawBandFn&& draw_band) const {
        const std::size_t role_count = roles.size();
        for (std::size_t index = 0; index < role_count; ++index) {
            const float top = index == 0 ? bounds.fTop
                : em_top + (em_bottom - em_top)
                    * (kRoleSplitOffset + static_cast<float>(index)
                        / static_cast<float>(role_count));
            const float bottom = index + 1 == role_count ? bounds.fBottom
                : em_top + (em_bottom - em_top)
                    * (kRoleSplitOffset + static_cast<float>(index + 1)
                        / static_cast<float>(role_count));
            const float gradient_top = index == 0 ? bounds.fTop : top - kRoleFeather;
            const float gradient_bottom = index + 1 == role_count
                ? bounds.fBottom : bottom + kRoleFeather;
            const float range = std::max(1.0F, gradient_bottom - gradient_top);
            const float fade_in = std::clamp((top - gradient_top) / range, 0.0F, 1.0F);
            const float fade_out = std::clamp((bottom - gradient_top) / range, 0.0F, 1.0F);

            const std::array<SkPoint, 2> pts{
                SkPoint::Make(0.0F, gradient_top),
                SkPoint::Make(0.0F, gradient_bottom),
            };
            const std::array<SkColor, 4> colors{
                SkColorSetARGB(index == 0 ? 255 : 0, 255, 255, 255),
                SkColorSetARGB(255, 255, 255, 255),
                SkColorSetARGB(255, 255, 255, 255),
                SkColorSetARGB(index + 1 == role_count ? 255 : 0, 255, 255, 255),
            };
            const std::array<SkScalar, 4> stops{0.0F, fade_in, fade_out, 1.0F};
            auto shader = detail::make_linear_gradient(pts, colors, stops);
            if (!shader) continue;

            SkAutoCanvasRestore layer_guard(canvas, true);
            canvas->saveLayer(&bounds, nullptr);
            draw_band(index);
            SkPaint mask_paint;
            mask_paint.setBlendMode(SkBlendMode::kDstIn);
            mask_paint.setShader(std::move(shader));
            canvas->drawRect(bounds, mask_paint);
        }
    }

    void draw_role_masked(SkCanvas* canvas, std::string_view text, float x, float y,
            float width, float size, bool bold, double progress,
            const RenderStyle& style, float opacity,
            std::span<const std::string> roles,
            std::optional<float> stroke_radius_override = std::nullopt,
            float role_box_top = std::numeric_limits<float>::quiet_NaN(),
            float role_box_height = 0.0F) {
        if (roles.size() < 2 || !style.role_colors) {
            const auto paint = roles.empty() ? global_paint(style)
                : role_paint(roles.front(), style);
            draw_masked(canvas, text, x, y, width, size, bold, progress, style,
                opacity, stroke_radius_override, &paint);
            return;
        }

        if (!std::isfinite(role_box_top)) {
            role_box_top = y + baseline_offset(size, bold) - size * 0.88F;
        }
        if (role_box_height <= 0.0F) role_box_height = size;
        float max_stroke = stroke_radius_override.value_or(style.stroke_width);
        if (!stroke_radius_override.has_value()) {
            for (const auto& role : roles) {
                max_stroke = std::max(max_stroke, role_paint(role, style).stroke_width);
            }
        }
        const SkRect bounds = SkRect::MakeLTRB(
            x - max_stroke - 4.0F,
            y - max_stroke - 4.0F,
            x + width + size + max_stroke + 4.0F,
            y + size * 1.5F + max_stroke + 4.0F);

        draw_multi_role_bands(canvas, bounds, role_box_top,
            role_box_top + role_box_height, roles, [&](std::size_t index) {
                const auto paint = role_paint(roles[index], style);
                draw_masked(canvas, text, x, y, width, size, bold, progress,
                    style, opacity, stroke_radius_override, &paint);
            });
    }

    float group_base_width(const LyricLine& line, std::size_t first,
            std::size_t count, const RenderStyle& style) {
        float base = 0.0F;
        for (std::size_t i = 0; i < count; ++i) {
            base += measure(line.chars[first + i].text, style.font_size, false);
            if (i + 1 < count) base += style.letter_spacing;
        }
        return base;
    }

    float group_ruby_width(const LyricLine& line, std::size_t first,
            const RenderStyle& style) {
        const auto& character = line.chars[first];
        return std::max(
            measure_track(character.ruby_above, style, false),
            measure_track(character.ruby_below, style, true));
    }

    float group_width(const LyricLine& line, std::size_t first,
            std::size_t count, const RenderStyle& style) {
        const float base = group_base_width(line, first, count, style);
        return style.ruby_isolate
            ? std::max(base, group_ruby_width(line, first, style)) : base;
    }

    float ruby_extra_gap(const LyricLine& line, std::size_t first,
            std::size_t count, std::size_t next_first, std::size_t next_count,
            const RenderStyle& style) {
        if (style.ruby_isolate) return 0.0F;
        const float ruby1 = group_ruby_width(line, first, style);
        const float ruby2 = group_ruby_width(line, next_first, style);
        if (ruby1 <= 0.0F || ruby2 <= 0.0F) return 0.0F;
        const float overflow = ruby1 - group_base_width(line, first, count, style)
            + ruby2 - group_base_width(line, next_first, next_count, style);
        return std::max(0.0F,
            overflow * 0.5F + style.ruby_letter_spacing - style.letter_spacing);
    }

    float measure_spaced_text(std::string_view text, float size, float spacing) {
        float w = 0.0F;
        const auto chars = detail::utf8_chars(text);
        for (std::size_t i = 0; i < chars.size(); ++i) {
            w += measure(chars[i], size, false);
            if (i + 1 < chars.size()) w += spacing;
        }
        return w;
    }

    RoleLabelLayout build_role_label_layout(std::span<const std::string> roles,
            const RenderStyle& style) {
        RoleLabelLayout layout;
        if (!style.show_role_labels) return layout;

        struct Visible {
            const CharacterProfile* profile{};
            const std::string* role_name{};
            float size{};
            float spacing{};
        };
        std::vector<Visible> visible;
        for (const auto& role : roles) {
            const auto it = style.character_profiles.find(role);
            if (it == style.character_profiles.end()) continue;
            const auto* profile = &it->second;
            if (!profile->show_label) continue;
            visible.push_back(Visible{
                profile,
                &role,
                std::round(style.font_size * profile->label_scale / 100.0F),
                style.letter_spacing * profile->label_scale / 100.0F,
            });
        }
        if (visible.empty()) return layout;

        const auto label_fill = [&](const CharacterProfile* p) {
            if (p) {
                if (p->display_color) return p->display_color;
                if (p->color_before) return p->color_before;
            }
            return style.before;
        };
        const auto label_stroke = [&](const CharacterProfile* p) {
            if (p && p->label_stroke_color) return p->label_stroke_color;
            return style.stroke_before;
        };

        const auto add_text_item = [&](std::string text, const CharacterProfile* p,
                float size, float spacing, float margin_left, float margin_right,
                float trailing_gap) {
            const float w = measure_spaced_text(text, size, spacing);
            layout.total_width += margin_left + w + trailing_gap + margin_right;
            layout.items.push_back(RoleLabelElement{
                false,
                nullptr,
                std::move(text),
                label_fill(p),
                label_stroke(p),
                size,
                spacing,
                w,
                margin_left,
                margin_right,
                0.0F,
                trailing_gap,
            });
        };

        const auto& pfx = style.role_label_prefix;
        const auto& sep = style.role_label_separator;
        const auto& sfx = style.role_label_suffix;

        if (!pfx.empty()) {
            const auto& first = visible.front();
            add_text_item(pfx, first.profile, first.size, first.spacing,
                0.0F, 0.0F, style.letter_spacing + 2.0F);
        }

        for (std::size_t vi = 0; vi < visible.size(); ++vi) {
            const auto& v = visible[vi];
            const auto* p = v.profile;
            const bool has_image_src = !p->image_path.empty() || !p->image_data.empty();
            const bool is_image_label = p->image_mode && has_image_src;
            const float margin_left = is_image_label ? p->label_margin_left : 0.0F;
            const float margin_right = is_image_label ? p->label_margin_right : 0.0F;
            const bool last_no_suffix = vi == visible.size() - 1 && sfx.empty();

            sk_sp<SkImage> image;
            if (is_image_label) {
                image = p->image_data.empty()
                    ? role_image_from_path(p->image_path)
                    : role_image_from_data(*v.role_name, p->image_data);
            }

            if (image && image->height() > 0) {
                const float img_w = static_cast<float>(image->width())
                    / static_cast<float>(image->height()) * v.size;
                const float gap = style.letter_spacing + 2.0F;
                layout.total_width += margin_left + img_w + gap + margin_right;
                layout.items.push_back(RoleLabelElement{
                    true,
                    std::move(image),
                    {},
                    0,
                    0,
                    v.size,
                    0.0F,
                    img_w,
                    margin_left,
                    margin_right,
                    p->label_offset_y,
                    gap,
                });
            } else {
                const std::string& label = p->display_name.empty()
                    ? *v.role_name : p->display_name;
                const float gap = last_no_suffix
                    ? style.letter_spacing : style.letter_spacing + 2.0F;
                add_text_item(label, p, v.size, v.spacing, margin_left, margin_right, gap);
            }

            if (vi < visible.size() - 1 && !sep.empty()) {
                add_text_item(sep, p, v.size, v.spacing,
                    0.0F, 0.0F, style.letter_spacing + 2.0F);
            }
        }

        if (!sfx.empty()) {
            const auto& last = visible.back();
            add_text_item(sfx, last.profile, last.size, last.spacing,
                0.0F, 0.0F, style.letter_spacing);
        }

        return layout;
    }

    float line_width(const LyricLine& line, const RenderStyle& style) {
        float width = 0.0F;
        std::string last_role_key;
        for (std::size_t i = 0; i < line.chars.size();) {
            const auto span = std::min(
                std::max<std::size_t>(1, line.chars[i].ruby_span),
                line.chars.size() - i);
            const auto key = role_key(line.chars[i].roles);
            if (line.chars[i].role_explicit && !key.empty() && key != last_role_key) {
                width += build_role_label_layout(line.chars[i].roles, style).total_width;
                last_role_key = key;
            }
            width += group_width(line, i, span, style);
            i += span;
            if (i < line.chars.size()) {
                const auto next_span = std::min(
                    std::max<std::size_t>(1, line.chars[i].ruby_span),
                    line.chars.size() - i);
                width += style.letter_spacing
                    + ruby_extra_gap(line, i - span, span, i, next_span, style);
            }
        }
        return width;
    }

    float draw_role_labels(SkCanvas* canvas, std::span<const std::string> roles,
            float cursor, float y, const RenderStyle& style, float opacity) {
        const auto layout = build_role_label_layout(roles, style);
        for (const auto& item : layout.items) {
            cursor += item.margin_left;
            if (item.is_image && item.image) {
                const float top = y + style.font_size - item.size + item.offset_y;
                SkPaint img_paint;
                img_paint.setAntiAlias(true);
                img_paint.setAlphaf(std::clamp(opacity, 0.0F, 1.0F));
                canvas->drawImageRect(
                    item.image,
                    SkRect::MakeXYWH(cursor, top, item.width, item.size),
                    SkSamplingOptions(SkFilterMode::kLinear, SkMipmapMode::kLinear),
                    &img_paint);
                cursor += item.width + item.trailing_gap;
            } else {
                const auto chars = detail::utf8_chars(item.text);
                for (std::size_t i = 0; i < chars.size(); ++i) {
                    const float cw = measure(chars[i], item.size, false);
                    draw_stroked(canvas, chars[i], cursor, y + style.font_size - item.size,
                        cw, item.size, style.font_bold, item.fill, item.stroke,
                        style.stroke_width, opacity);
                    cursor += cw;
                    if (i + 1 < chars.size()) cursor += item.spacing;
                }
                cursor += item.trailing_gap;
            }
            cursor += item.margin_right;
        }
        return cursor;
    }

    void draw_ruby_track(SkCanvas* canvas, const RubyTrack& track, float x, float y,
            float group_width_value, Seconds group_start, Seconds group_end,
            Seconds time, const RenderStyle& style, float opacity,
            std::span<const std::string> roles, bool lower) {
        if (track.text.empty()) return;
        const float font_size = native_ruby_font_size(
            lower ? style.ruby2_size : style.ruby_size);
        const float letter_spacing = lower
            ? style.ruby2_letter_spacing : style.ruby_letter_spacing;
        const float ruby_stroke = lower
            ? style.ruby2_stroke_width : style.ruby_stroke_width;
        const bool bold = lower ? style.ruby2_bold : style.ruby_bold;
        const float track_width = measure_track(track, style, lower);
        const float role_box_top = y + baseline_offset(font_size, bold)
            - font_size * 0.88F;
        const float role_box_height = font_size;

        const auto draw_chunk_token = [&](std::string_view text, float start_x,
                double chunk_progress) -> float {
            const auto characters = detail::utf8_chars(text);
            float total = 0.0F;
            std::vector<float> widths;
            widths.reserve(characters.size());
            for (const auto& ch : characters) {
                const float w = measure(ch, font_size, bold);
                widths.push_back(w);
                total += w;
            }
            if (characters.size() > 1) {
                total += static_cast<float>(characters.size() - 1) * letter_spacing;
            }

            const auto* shape = token_shape(characters, widths, letter_spacing,
                font_size, bold);
            const SkRect ink = compute_reveal_rect(shape, start_x, y, total,
                font_size, ruby_stroke, 1.5F);
            const double clamped_progress = std::clamp(chunk_progress, 0.0, 1.0);
            const float reveal = ink.fLeft
                + static_cast<float>(clamped_progress)
                    * std::max(0.0F, ink.fRight - ink.fLeft);
            const SkRect clip_rect = SkRect::MakeLTRB(
                ink.fLeft, ink.fTop, reveal, ink.fBottom);

            const auto draw_token_pair = [&](const TextPaint& paint) {
                if (!shape) return;
                detail::draw_glyph_shape(canvas, *shape, start_x, y, paint.before,
                    paint.stroke_before, native_text_stroke_width(ruby_stroke), opacity);
                if (clamped_progress <= 0.0) return;
                SkAutoCanvasRestore clip_guard(canvas, true);
                canvas->clipRect(clip_rect, true);
                const float after_stroke = ruby_stroke > 0.0F ? ruby_stroke + 0.5F : 0.0F;
                detail::draw_glyph_shape(canvas, *shape, start_x, y, paint.after,
                    paint.stroke_after, native_text_stroke_width(after_stroke), opacity);
            };

            if (roles.size() < 2 || !style.role_colors) {
                const auto paint = roles.empty() ? global_paint(style)
                    : role_paint(roles.front(), style);
                draw_token_pair(paint);
                return total;
            }

            const SkRect bounds = SkRect::MakeLTRB(
                ink.fLeft - ruby_stroke - 4.0F,
                ink.fTop - ruby_stroke - 4.0F,
                ink.fRight + ruby_stroke + 4.0F,
                ink.fBottom + ruby_stroke + 4.0F);
            draw_multi_role_bands(canvas, bounds, role_box_top,
                role_box_top + role_box_height, roles, [&](std::size_t index) {
                    draw_token_pair(role_paint(roles[index], style));
                });
            return total;
        };

        const auto draw_chunk_char = [&](std::string_view text, float start_x,
                double chunk_progress) -> float {
            const auto characters = detail::utf8_chars(text);
            float total = 0.0F;
            std::vector<float> widths;
            widths.reserve(characters.size());
            for (const auto& character : characters) {
                const float w = measure(character, font_size, false);
                widths.push_back(w);
                total += w;
            }
            if (characters.size() > 1) {
                total += static_cast<float>(characters.size() - 1) * letter_spacing;
            }

            const double progress = std::clamp(chunk_progress, 0.0, 1.0);
            const double count = static_cast<double>(characters.size());
            float draw_x = start_x;
            for (std::size_t i = 0; i < characters.size(); ++i) {
                const double local = std::clamp(
                    progress * count - static_cast<double>(i), 0.0, 1.0);
                draw_role_masked(canvas, characters[i], draw_x, y, widths[i],
                    font_size, bold, local, style, opacity, roles, ruby_stroke,
                    role_box_top, role_box_height);
                draw_x += widths[i];
                if (i + 1 < characters.size()) draw_x += letter_spacing;
            }
            return total;
        };

        const auto draw_chunk = [&](std::string_view text, float start_x,
                double chunk_progress) -> float {
            return lower
                ? draw_chunk_token(text, start_x, chunk_progress)
                : draw_chunk_char(text, start_x, chunk_progress);
        };

        float cursor = x + (group_width_value - track_width) * 0.5F;
        if (track.timing.size() > 1) {
            for (std::size_t i = 0; i < track.timing.size(); ++i) {
                const auto& item = track.timing[i];
                const Seconds start = group_start + item.offset;
                const Seconds end = i + 1 < track.timing.size()
                    ? group_start + track.timing[i + 1].offset : group_end;
                cursor += draw_chunk(item.text, cursor,
                    temporal_progress(time, start, end));
                if (i + 1 < track.timing.size()) cursor += letter_spacing;
            }
        } else {
            draw_chunk(track.text, cursor,
                temporal_progress(time, group_start, group_end));
        }
    }

    void draw_line(SkCanvas* canvas, const LyricLine& line, const LineState& state,
            std::size_t slot, Seconds time, const RenderStyle& style,
            const EngineConfig& config) {
        const float line_opacity = std::clamp(
            static_cast<float>(state.opacity), 0.0F, 1.0F);
        if (line_opacity <= 0.0F) return;

        const float total_width = line_width(line, style);
        float cursor = line_layout_x(state, slot, style.line1_x,
            style.line2_right, total_width);
        const float css_y = line_layout_y(state, slot, style.line1_y, style.line2_y);
        const auto main_metrics = css_line_metrics(
            style.font_size, style.font_bold, kMainLineHeight);
        const float y = layout_top_from_css_line_top(
            css_y, style.font_size, style.font_bold, kMainLineHeight);
        const float upper_ruby_size = native_ruby_font_size(style.ruby_size);
        const float lower_ruby_size = native_ruby_font_size(style.ruby2_size);
        const float upper_ruby_y = layout_top_from_css_line_top(
            css_y - style.ruby_above_offset - upper_ruby_size * kRubyLineHeight,
            upper_ruby_size, style.ruby_bold, kRubyLineHeight);
        const float lower_ruby_y = layout_top_from_css_line_top(
            css_y + main_metrics.height + style.ruby_below_offset,
            lower_ruby_size, style.ruby2_bold, kRubyLineHeight);
        const float main_role_box_top = y + baseline_offset(style.font_size, style.font_bold)
            - style.font_size * 0.88F;
        const float main_role_box_height = style.font_size;

        SkAutoCanvasRestore fade_guard(canvas, true);
        float opacity = line_opacity;
        if (line_opacity < 0.999F) {
            const SkRect design_rect = SkRect::MakeWH(
                detail::kDesignWidth, detail::kDesignHeight);
            canvas->saveLayerAlphaf(&design_rect, line_opacity);
            opacity = 1.0F;
        }

        if (state.indicator_visible) {
            const float size = config.indicator.size;
            const float radius = size * 0.5F;
            const float base_x = cursor + config.indicator.offset_x;
            const float base_y = css_y - (style.ruby_size + style.ruby_above_offset
                + config.indicator.offset_y);
            const float drawn_radius = std::max(
                0.0F, radius - config.indicator.stroke_width * 0.5F);
            for (std::size_t i = 0; i < state.indicator_opacity.size(); ++i) {
                const float alpha = static_cast<float>(state.indicator_opacity[i]) * opacity;
                if (alpha <= 0.0F) continue;
                const float cx = base_x + radius
                    + static_cast<float>(i) * (size + config.indicator.spacing);
                const float cy = base_y - size + radius;

                SkPaint fill_paint;
                fill_paint.setAntiAlias(true);
                fill_paint.setStyle(SkPaint::kFill_Style);
                fill_paint.setColor(detail::sk_color_from_color(config.indicator.fill, alpha));
                canvas->drawCircle(cx, cy, drawn_radius, fill_paint);

                if (config.indicator.stroke_width > 0.0F) {
                    SkPaint stroke_paint;
                    stroke_paint.setAntiAlias(true);
                    stroke_paint.setStyle(SkPaint::kStroke_Style);
                    stroke_paint.setStrokeWidth(config.indicator.stroke_width);
                    stroke_paint.setColor(
                        detail::sk_color_from_color(config.indicator.stroke, alpha));
                    canvas->drawCircle(cx, cy, drawn_radius, stroke_paint);
                }
            }
        }

        std::string last_role_key;
        for (std::size_t i = 0; i < line.chars.size();) {
            const auto span = std::min(
                std::max<std::size_t>(1, line.chars[i].ruby_span),
                line.chars.size() - i);
            const float width = group_width(line, i, span, style);
            const auto key = role_key(line.chars[i].roles);
            if (line.chars[i].role_explicit && !key.empty() && key != last_role_key) {
                cursor = draw_role_labels(canvas, line.chars[i].roles, cursor, y, style, opacity);
                last_role_key = key;
            }

            const float base_width = group_base_width(line, i, span, style);
            float char_cursor = cursor + (width - base_width) * 0.5F;
            for (std::size_t j = 0; j < span; ++j) {
                const auto& character = line.chars[i + j];
                const float char_width = measure(character.text, style.font_size, false);
                const double progress = i + j < state.chars.size()
                    ? state.chars[i + j].progress : 0.0;
                draw_role_masked(canvas, character.text, char_cursor, y, char_width,
                    style.font_size, style.font_bold, progress, style, opacity,
                    character.roles, std::nullopt, main_role_box_top, main_role_box_height);
                char_cursor += char_width;
                if (j + 1 < span) char_cursor += style.letter_spacing;
            }

            const auto& first = line.chars[i];
            const Seconds group_start = first.start_time;
            const Seconds group_end = line.chars[i + span - 1].end_time;
            draw_ruby_track(canvas, first.ruby_above, cursor, upper_ruby_y,
                width, group_start, group_end, time, style, opacity,
                first.roles, false);
            draw_ruby_track(canvas, first.ruby_below, cursor, lower_ruby_y,
                width, group_start, group_end, time, style, opacity,
                first.roles, true);

            const std::size_t next = i + span;
            cursor += width;
            if (next < line.chars.size()) {
                const auto next_span = std::min(
                    std::max<std::size_t>(1, line.chars[next].ruby_span),
                    line.chars.size() - next);
                cursor += style.letter_spacing
                    + ruby_extra_gap(line, i, span, next, next_span, style);
            }
            i = next;
        }
    }

    bool render_attached_frame(
            const PreparedDocument& document,
            const FrameState& frame,
            Seconds current_time,
            const EngineConfig& config,
            const RenderStyle& style,
            bool draw_background_layer) {
        auto* canvas = target.canvas();
        if (!canvas) return false;
        if (!initialized && !initialize()) return false;

        SkAutoCanvasRestore guard(canvas, true);
        if (draw_background_layer) {
            canvas->clear(detail::sk_color_from_packed(style.background, 1.0F));
        }
        static_cast<void>(target.apply_design_transform(canvas));

        for (std::size_t slot = 0; slot < frame.has_line.size(); ++slot) {
            if (!frame.has_line[slot]) continue;
            const std::size_t source = frame.slots[slot].source_line;
            if (source < document.lines.size()) {
                draw_line(canvas, document.lines[source], frame.slots[slot], slot,
                    current_time, style, config);
            }
        }
        return true;
    }

    bool render_attached(const PreparedDocument& document, Seconds current_time,
            const EngineConfig& config, const RenderStyle& style,
            bool draw_background_layer) {
        const auto frame = evaluate_frame(document, current_time, config);
        return render_attached_frame(document, frame, current_time, config, style,
            draw_background_layer);
    }
};

LyricRenderer::LyricRenderer() : impl_(std::make_unique<Impl>()) {}
LyricRenderer::~LyricRenderer() = default;
LyricRenderer::LyricRenderer(LyricRenderer&&) noexcept = default;
LyricRenderer& LyricRenderer::operator=(LyricRenderer&&) noexcept = default;

bool LyricRenderer::initialize() {
    return initialize({});
}

bool LyricRenderer::initialize(const FontCollection& fonts) {
    return impl_ && impl_->initialize(fonts);
}

void LyricRenderer::shutdown() {
    if (impl_) impl_->shutdown();
}

void LyricRenderer::set_font_family(std::wstring family) {
    if (impl_) impl_->set_font_family(std::move(family));
}

void LyricRenderer::set_font_families(std::vector<std::wstring> families) {
    if (impl_) impl_->set_font_families(std::move(families));
}

const std::wstring& LyricRenderer::font_family() const noexcept {
    static const std::wstring empty;
    return impl_ ? impl_->font_family : empty;
}

const std::vector<std::wstring>& LyricRenderer::font_families() const noexcept {
    static const std::vector<std::wstring> empty;
    return impl_ ? impl_->font_families : empty;
}

RendererBackendInfo LyricRenderer::backend_info() const noexcept {
    return {
        .backend = RendererBackend::skia,
        .name = "Skia",
        .hardware_accelerated = impl_ ? impl_->target.hardware_accelerated : false,
    };
}

bool LyricRenderer::attach_target(const NativeRenderTarget& target) {
    return impl_ && impl_->target.attach(target);
}

bool LyricRenderer::attach_canvas(void* skia_canvas, std::uint32_t canvas_width,
        std::uint32_t canvas_height, float dpi_scale) {
    return attach_target(NativeRenderTarget{
        .kind = RenderTargetKind::skia_canvas,
        .handle = skia_canvas,
        .width = canvas_width,
        .height = canvas_height,
        .dpi_scale = dpi_scale,
    });
}

bool LyricRenderer::attach_rgba8_buffer(void* pixels, std::uint32_t width,
        std::uint32_t height, float dpi_scale) {
    return attach_pixel_buffer(pixels, width, height, 0, false, dpi_scale);
}

bool LyricRenderer::attach_pixel_buffer(void* pixels, std::uint32_t width,
        std::uint32_t height, std::size_t row_bytes, bool bgra, float dpi_scale) {
    return impl_ && impl_->target.attach_pixel_buffer(
        pixels, width, height, row_bytes, bgra, dpi_scale);
}

bool LyricRenderer::render(const PreparedDocument& document, Seconds current_time,
        const EngineConfig& config, const RenderStyle& style) {
    return impl_ && impl_->render_attached(document, current_time, config, style, true);
}

bool LyricRenderer::render_overlay(const PreparedDocument& document, Seconds current_time,
        const EngineConfig& config, const RenderStyle& style) {
    return impl_ && impl_->render_attached(document, current_time, config, style, false);
}

bool LyricRenderer::render_overlay_frame(const PreparedDocument& document,
        const FrameState& frame, Seconds current_time, const EngineConfig& config,
        const RenderStyle& style) {
    return impl_ && impl_->render_attached_frame(
        document, frame, current_time, config, style, false);
}

}
