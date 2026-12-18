#include "kirakara/show/skia/song_title_renderer.hpp"
#include "font_resolver.hpp"
#include "skia_common.hpp"
#include "skia_compat.hpp"

#include <include/core/SkCanvas.h>
#include <include/core/SkColor.h>
#include <include/core/SkFont.h>
#include <include/core/SkImage.h>
#include <include/core/SkImageInfo.h>
#include <include/core/SkPaint.h>
#include <include/core/SkRect.h>
#include <include/core/SkSamplingOptions.h>
#include <include/core/SkSurface.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace kirakara::show::skia {
namespace {

constexpr float kStrokeScale = 2.2F;
constexpr float kMinSupersample = 1.0F;
constexpr float kMaxSupersample = 4.0F;
constexpr int kMaxBlockSurfaceDim = 4096;

}

struct SongTitleRenderer::Impl {
    detail::FontResolver font_resolver;
    detail::AttachedTarget target;
    bool initialized{};
    const void* cached_resource_domain{};
    bool cached_hardware_accelerated{};
    std::unordered_map<std::string, std::shared_ptr<const detail::CachedGlyphShape>> glyph_cache;
    std::unordered_map<std::string, detail::LineMetrics> line_metrics_cache;

    struct CachedBlockImage {
        sk_sp<SkImage> image;
        float left{};
        float top{};
        float width{};
        float height{};
    };
    std::unordered_map<std::string, CachedBlockImage> block_image_cache;
    static constexpr std::size_t kMaxBlockImageCache = 16;
    static constexpr std::size_t kMaxGlyphCache = 2048;

    struct MeasuredBlock {
        struct Line {
            std::vector<std::shared_ptr<const detail::CachedGlyphShape>> glyphs;
            float width{};
            float left{};
            float top{};
        };
        std::vector<Line> lines;
        float left{};
        float top{};
        float width{};
        float height{};
    };

    bool initialize(const FontCollection& fonts = {}) {
        if (initialized) return true;
        if (!font_resolver.initialize(nullptr, fonts)) return false;
        initialized = true;
        return true;
    }

    void shutdown() {
        target.clear();
        cached_resource_domain = nullptr;
        cached_hardware_accelerated = false;
        glyph_cache.clear();
        line_metrics_cache.clear();
        block_image_cache.clear();
        font_resolver.reset();
        initialized = false;
    }

    void sync_resource_domain() noexcept {
        const void* next_domain = detail::canvas_resource_domain(target.canvas());
        const bool next_hw = target.hardware_accelerated;
        if (next_domain != cached_resource_domain || next_hw != cached_hardware_accelerated) {
            block_image_cache.clear();
            cached_resource_domain = next_domain;
            cached_hardware_accelerated = next_hw;
        }
    }

    void invalidate_block_cache() noexcept {
        block_image_cache.clear();
    }

    std::string font_style_key(const SongTitleStyle& style) {
        if (!initialized) {
            static_cast<void>(initialize());
        }
        const auto& font = font_resolver.resolve(style.font_families, style.font_bold);
        std::string key = std::to_string(font.id);
        key.push_back('|');
        key += std::to_string(static_cast<int>(std::lround(style.font_size * 100.0F)));
        return key;
    }

    std::string block_cache_key(const SongTitleBlock& block, int scale_bucket) {
        std::string key = font_style_key(block.style);
        key.push_back('|');
        key += std::to_string(scale_bucket);
        key.push_back('|');
        key += std::to_string(static_cast<int>(block.style.align));
        key.push_back('|');
        key += std::to_string(static_cast<int>(std::lround(block.style.x * 100.0F)));
        key.push_back(',');
        key += std::to_string(static_cast<int>(std::lround(block.style.y * 100.0F)));
        key.push_back('|');
        key += std::to_string(static_cast<int>(std::lround(block.style.letter_spacing * 100.0F)));
        key.push_back(',');
        key += std::to_string(static_cast<int>(std::lround(block.style.line_spacing * 100.0F)));
        key.push_back('|');
        key += std::to_string(block.style.color);
        key.push_back(',');
        key += std::to_string(block.style.stroke_color);
        key.push_back(',');
        key += std::to_string(static_cast<int>(std::lround(block.style.stroke_width * 100.0F)));
        for (const auto& line : block.lines) {
            key.push_back('|');
            key += std::to_string(line.size());
            key.push_back(':');
            key += line;
        }
        return key;
    }

    detail::LineMetrics natural_line_metrics(const SongTitleStyle& style) {
        const std::string key = font_style_key(style) + "|line";
        if (const auto found = line_metrics_cache.find(key);
                found != line_metrics_cache.end()) {
            return found->second;
        }
        const auto& font_state = font_resolver.resolve(style.font_families, style.font_bold);
        const SkFont font = font_resolver.make_primary_font(font_state, style.font_size);
        const auto result = detail::natural_metrics_from_font(font, style.font_size);
        line_metrics_cache.emplace(key, result);
        return result;
    }

    float css_layout_top(float css_top, const SongTitleStyle& style) {
        const auto natural = natural_line_metrics(style);
        return css_top + (style.font_size - natural.height) * 0.5F;
    }

    std::shared_ptr<const detail::CachedGlyphShape> glyph(std::string_view text,
            const SongTitleStyle& style) {
        std::string key = font_style_key(style);
        key.push_back('|');
        key += text;
        if (const auto found = glyph_cache.find(key); found != glyph_cache.end()) {
            return found->second;
        }

        const auto& font_state = font_resolver.resolve(style.font_families, style.font_bold);
        const float baseline = natural_line_metrics(style).baseline;
        auto created = std::make_shared<detail::CachedGlyphShape>(
            detail::build_glyph_shape(
                font_resolver, font_state, text, style.font_size, baseline));
        glyph_cache.emplace(std::move(key), created);
        return created;
    }

    MeasuredBlock measure_block(const SongTitleBlock& block) {
        MeasuredBlock result;
        struct RawLine {
            std::vector<std::shared_ptr<const detail::CachedGlyphShape>> glyphs;
            float width{};
        };
        std::vector<RawLine> raws;
        raws.reserve(block.lines.size());
        float paragraph_width = 0.0F;

        for (const auto& line : block.lines) {
            RawLine raw;
            const auto characters = detail::utf8_chars(line);
            raw.glyphs.reserve(characters.size());
            for (const auto& character : characters) {
                auto cached = glyph(character, block.style);
                if (!cached) continue;
                raw.width += cached->advance;
                raw.glyphs.push_back(std::move(cached));
            }
            if (raw.glyphs.size() > 1) {
                raw.width += static_cast<float>(raw.glyphs.size() - 1)
                    * block.style.letter_spacing;
            }
            paragraph_width = std::max(paragraph_width, raw.width);
            raws.push_back(std::move(raw));
        }
        if (raws.empty()) return result;

        const auto natural = natural_line_metrics(block.style);
        SkRect union_rect = SkRect::MakeEmpty();
        bool has_rect = false;

        for (std::size_t line_index = 0; line_index < raws.size(); ++line_index) {
            MeasuredBlock::Line line;
            line.glyphs = std::move(raws[line_index].glyphs);
            line.width = raws[line_index].width;
            line.left = song_title_line_start_x(
                block.style.align, block.style.x, line.width, paragraph_width);
            const float css_top = block.style.y
                + static_cast<float>(line_index)
                    * (block.style.font_size + block.style.line_spacing);
            line.top = css_layout_top(css_top, block.style);

            detail::join_bounds(union_rect, has_rect, SkRect::MakeXYWH(
                line.left, line.top, std::max(1.0F, line.width), natural.height));

            float glyph_x = 0.0F;
            for (const auto& cached : line.glyphs) {
                if (cached && cached->has_bounds) {
                    SkRect shifted = cached->bounds;
                    shifted.offset(line.left + glyph_x, line.top);
                    detail::join_bounds(union_rect, has_rect, shifted);
                }
                glyph_x += (cached ? cached->advance : 0.0F) + block.style.letter_spacing;
            }
            result.lines.push_back(std::move(line));
        }

        if (has_rect) {
            result.left = union_rect.fLeft;
            result.top = union_rect.fTop;
            result.width = std::max(0.0F, union_rect.width());
            result.height = std::max(0.0F, union_rect.height());
        }
        return result;
    }

    void draw_measured_block(SkCanvas* canvas, const MeasuredBlock& measured,
            const SongTitleBlock& block, float opacity) const {
        const float stroke_pen = block.style.stroke_width > 0.0F
            ? block.style.stroke_width * kStrokeScale : 0.0F;
        for (const auto& line : measured.lines) {
            float glyph_x = 0.0F;
            for (const auto& cached : line.glyphs) {
                if (!cached) continue;
                detail::draw_glyph_shape(
                    canvas, *cached, line.left + glyph_x, line.top,
                    block.style.color, block.style.stroke_color,
                    stroke_pen, opacity);
                glyph_x += cached->advance + block.style.letter_spacing;
            }
        }
    }

    bool render_block_image(SkCanvas* target_canvas, const MeasuredBlock& measured,
            const SongTitleBlock& block, float supersample, CachedBlockImage& out) {
        const float pad = block.style.stroke_width * kStrokeScale + 4.0F;
        const float left = std::floor(measured.left - pad * 0.5F);
        const float top = std::floor(measured.top - pad * 0.5F);
        const float right = std::ceil(measured.left + measured.width + pad * 0.5F);
        const float bottom = std::ceil(measured.top + measured.height + pad * 0.5F);
        const float bw = std::max(1.0F, right - left);
        const float bh = std::max(1.0F, bottom - top);

        const float pixel_wf = std::round(bw * supersample);
        const float pixel_hf = std::round(bh * supersample);
        if (!std::isfinite(pixel_wf) || !std::isfinite(pixel_hf)
                || pixel_wf > static_cast<float>(kMaxBlockSurfaceDim)
                || pixel_hf > static_cast<float>(kMaxBlockSurfaceDim)) {
            return false;
        }
        const int pixel_w = std::max(1, static_cast<int>(pixel_wf));
        const int pixel_h = std::max(1, static_cast<int>(pixel_hf));
        const auto info = SkImageInfo::MakeN32Premul(pixel_w, pixel_h);

        sk_sp<SkSurface> surface = target_canvas ? target_canvas->makeSurface(info) : nullptr;
        if (!surface) {
            surface = SkSurfaces::Raster(info);
        }
        if (!surface) return false;

        auto* offscreen = surface->getCanvas();
        offscreen->clear(SK_ColorTRANSPARENT);
        offscreen->scale(
            static_cast<float>(pixel_w) / bw,
            static_cast<float>(pixel_h) / bh);
        offscreen->translate(-left, -top);

        draw_measured_block(offscreen, measured, block, 1.0F);

        auto snapshot = surface->makeImageSnapshot();
        if (!snapshot) return false;
        out.image = std::move(snapshot);
        out.left = left;
        out.top = top;
        out.width = bw;
        out.height = bh;
        return true;
    }

    bool render(const SongTitleConfig& config, Seconds project_time,
            Seconds lyric_fade_duration) {
        auto* canvas = target.canvas();
        if (!canvas) return false;
        if (!initialized && !initialize()) return false;

        if (glyph_cache.size() >= kMaxGlyphCache) {
            glyph_cache.clear();
        }

        const float opacity = song_title_text_opacity(
            project_time, config, lyric_fade_duration);
        if (opacity <= 0.0F) return true;

        SkAutoCanvasRestore guard(canvas, true);
        static_cast<void>(target.apply_design_transform(canvas));

        const float raw_scale = canvas->getTotalMatrix().getMaxScale();
        const float supersample = std::clamp(
            raw_scale > 0.0F && std::isfinite(raw_scale) ? std::max(raw_scale, 2.0F) : 2.0F,
            kMinSupersample, kMaxSupersample);
        const int scale_bucket = static_cast<int>(std::lround(supersample * 4.0F));
        const float effective_supersample = static_cast<float>(scale_bucket) * 0.25F;

        SkPaint draw_paint;
        draw_paint.setAntiAlias(true);
        draw_paint.setAlphaf(std::clamp(opacity, 0.0F, 1.0F));

        for (const auto& block : config.blocks) {
            if (block.lines.empty()) continue;
            std::string key = block_cache_key(block, scale_bucket);
            if (const auto found = block_image_cache.find(key);
                    found != block_image_cache.end()) {
                const auto& entry = found->second;
                canvas->drawImageRect(
                    entry.image,
                    SkRect::MakeXYWH(entry.left, entry.top, entry.width, entry.height),
                    SkSamplingOptions(SkFilterMode::kLinear, SkMipmapMode::kNone),
                    &draw_paint);
                continue;
            }

            const auto measured = measure_block(block);
            if (measured.lines.empty()) continue;

            CachedBlockImage entry;
            if (render_block_image(canvas, measured, block, effective_supersample, entry)) {
                if (block_image_cache.size() >= kMaxBlockImageCache) {
                    block_image_cache.clear();
                }
                canvas->drawImageRect(
                    entry.image,
                    SkRect::MakeXYWH(entry.left, entry.top, entry.width, entry.height),
                    SkSamplingOptions(SkFilterMode::kLinear, SkMipmapMode::kNone),
                    &draw_paint);
                block_image_cache.emplace(std::move(key), std::move(entry));
            } else {
                draw_measured_block(canvas, measured, block, opacity);
            }
        }
        return true;
    }
};

SongTitleRenderer::SongTitleRenderer() : impl_(std::make_unique<Impl>()) {}
SongTitleRenderer::~SongTitleRenderer() = default;
SongTitleRenderer::SongTitleRenderer(SongTitleRenderer&&) noexcept = default;
SongTitleRenderer& SongTitleRenderer::operator=(SongTitleRenderer&&) noexcept = default;

bool SongTitleRenderer::initialize() {
    return initialize({});
}

bool SongTitleRenderer::initialize(const FontCollection& fonts) {
    return impl_ && impl_->initialize(fonts);
}

void SongTitleRenderer::shutdown() {
    if (impl_) impl_->shutdown();
}

void SongTitleRenderer::invalidate_block_cache() noexcept {
    if (impl_) impl_->invalidate_block_cache();
}

bool SongTitleRenderer::attach_target(const NativeRenderTarget& target) {
    if (!impl_ || !impl_->target.attach(target)) return false;
    impl_->sync_resource_domain();
    return true;
}

bool SongTitleRenderer::attach_canvas(void* skia_canvas, std::uint32_t canvas_width,
        std::uint32_t canvas_height, float dpi_scale) {
    return attach_target(NativeRenderTarget{
        .kind = RenderTargetKind::skia_canvas,
        .handle = skia_canvas,
        .width = canvas_width,
        .height = canvas_height,
        .dpi_scale = dpi_scale,
    });
}

bool SongTitleRenderer::attach_pixel_buffer(void* pixels, std::uint32_t width,
        std::uint32_t height, std::size_t row_bytes, bool bgra, float dpi_scale) {
    if (!impl_ || !impl_->target.attach_pixel_buffer(
            pixels, width, height, row_bytes, bgra, dpi_scale)) {
        return false;
    }
    impl_->sync_resource_domain();
    return true;
}

bool SongTitleRenderer::render(const SongTitleConfig& config, Seconds project_time,
        Seconds lyric_fade_duration) {
    return impl_ && impl_->render(config, project_time, lyric_fade_duration);
}

}
