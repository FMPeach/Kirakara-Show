#pragma once

#include <include/core/SkCanvas.h>
#include <include/core/SkColor.h>
#include <include/core/SkFont.h>
#include <include/core/SkImage.h>
#include <include/core/SkPaint.h>
#include <include/core/SkPath.h>
#include <include/core/SkPathBuilder.h>
#include <include/core/SkPoint.h>
#include <include/core/SkRect.h>
#include <include/core/SkRefCnt.h>
#include <include/core/SkShader.h>
#include <include/core/SkSpan.h>
#include <include/core/SkTileMode.h>

#if __has_include(<include/effects/SkGradient.h>)
#include <include/effects/SkGradient.h>
#define KIRAKARA_SKIA_HAS_GRADIENT_V2 1
#else
#include <include/effects/SkGradientShader.h>
#define KIRAKARA_SKIA_HAS_GRADIENT_V2 0
#endif

#if __has_include(<include/core/SkPathUtils.h>)
#include <include/core/SkPathUtils.h>
#define KIRAKARA_SKIA_HAS_PATH_UTILS 1
#else
#define KIRAKARA_SKIA_HAS_PATH_UTILS 0
#endif

#include <array>
#include <concepts>
#include <optional>
#include <span>
#include <utility>
#include <vector>

namespace kirakara::show::skia::detail {

inline sk_sp<SkShader> make_linear_gradient(
        const std::array<SkPoint, 2>& pts,
        std::span<const SkColor> colors,
        std::span<const SkScalar> stops) {
    if (colors.empty() || colors.size() != stops.size()) return nullptr;
#if KIRAKARA_SKIA_HAS_GRADIENT_V2
    std::vector<SkColor4f> colors4f;
    colors4f.reserve(colors.size());
    for (const SkColor color : colors) {
        colors4f.push_back(SkColor4f::FromColor(color));
    }
    const SkGradient::Colors grad_colors(
        SkSpan<const SkColor4f>(colors4f.data(), colors4f.size()),
        SkSpan<const float>(stops.data(), stops.size()),
        SkTileMode::kClamp);
    return SkShaders::LinearGradient(
        pts.data(),
        SkGradient(grad_colors, SkGradient::Interpolation{}),
        nullptr);
#else
    return SkGradientShader::MakeLinear(
        pts.data(), colors.data(), stops.data(),
        static_cast<int>(colors.size()), SkTileMode::kClamp);
#endif
}

inline sk_sp<SkShader> make_linear_gradient(
        const std::array<SkPoint, 2>& pts,
        const std::array<SkColor, 4>& colors,
        const std::array<SkScalar, 4>& stops) {
    return make_linear_gradient(
        pts,
        std::span<const SkColor>(colors.data(), colors.size()),
        std::span<const SkScalar>(stops.data(), stops.size()));
}

template <typename Font = SkFont>
inline void font_get_width(const Font& font, SkGlyphID glyph, SkScalar& advance) {
    if constexpr (requires {
            font.getWidths(SkSpan<const SkGlyphID>{}, SkSpan<SkScalar>{});
        }) {
        font.getWidths(SkSpan<const SkGlyphID>(&glyph, 1), SkSpan<SkScalar>(&advance, 1));
    } else {
        font.getWidths(&glyph, 1, &advance);
    }
}

template <typename Font = SkFont>
inline void font_get_width_bounds(const Font& font, SkGlyphID glyph,
        SkScalar& advance, SkRect& bounds) {
    if constexpr (requires {
            font.getWidthsBounds(
                SkSpan<const SkGlyphID>{}, SkSpan<SkScalar>{}, SkSpan<SkRect>{}, nullptr);
        }) {
        font.getWidthsBounds(
            SkSpan<const SkGlyphID>(&glyph, 1),
            SkSpan<SkScalar>(&advance, 1),
            SkSpan<SkRect>(&bounds, 1),
            nullptr);
    } else {
        font.getWidthsBounds(&glyph, 1, &advance, &bounds, nullptr);
    }
}

template <typename Font = SkFont>
inline bool font_get_path(const Font& font, SkGlyphID glyph, SkPath& out_path) {
    if constexpr (requires {
            { font.getPath(glyph) } -> std::same_as<std::optional<SkPath>>;
        }) {
        auto path = font.getPath(glyph);
        if (!path.has_value()) return false;
        out_path = std::move(*path);
        return true;
    } else {
        return font.getPath(glyph, &out_path);
    }
}

template <typename Canvas = SkCanvas>
inline void canvas_draw_single_glyph(Canvas* canvas, SkGlyphID glyph,
        SkPoint position, SkPoint origin, const SkFont& font, const SkPaint& paint) {
    if constexpr (requires {
            canvas->drawGlyphs(
                SkSpan<const SkGlyphID>{}, SkSpan<const SkPoint>{}, origin, font, paint);
        }) {
        canvas->drawGlyphs(
            SkSpan<const SkGlyphID>(&glyph, 1),
            SkSpan<const SkPoint>(&position, 1),
            origin, font, paint);
    } else {
        canvas->drawGlyphs(1, &glyph, &position, origin, font, paint);
    }
}

template <typename Canvas = SkCanvas>
inline bool canvas_is_hardware_accelerated(const Canvas* canvas) noexcept {
    if (!canvas) return false;
    if (canvas->recordingContext() != nullptr) return true;
    if constexpr (requires { canvas->recorder(); }) {
        if (canvas->recorder() != nullptr) return true;
    }
    return false;
}

template <typename Canvas = SkCanvas>
inline const void* canvas_resource_domain(const Canvas* canvas) noexcept {
    if (!canvas) return nullptr;
    if (const auto* ctx = canvas->recordingContext()) return ctx;
    if constexpr (requires { canvas->recorder(); }) {
        if (const auto* rec = canvas->recorder()) return rec;
    }
    return nullptr;
}

template <typename Path = SkPath>
inline bool widen_stroke_path(const Path& src, const SkPaint& stroke_paint,
        Path& dst) {
#if KIRAKARA_SKIA_HAS_PATH_UTILS
    if constexpr (requires {
            skpathutils::FillPathWithPaint(src, stroke_paint, &dst);
        }) {
        return skpathutils::FillPathWithPaint(src, stroke_paint, &dst);
    } else {
        SkPathBuilder builder;
        if (!skpathutils::FillPathWithPaint(src, stroke_paint, &builder)) return false;
        dst = builder.detach();
        return true;
    }
#else
    static_cast<void>(src);
    static_cast<void>(stroke_paint);
    static_cast<void>(dst);
    return false;
#endif
}

template <typename Image = SkImage>
inline sk_sp<Image> make_raster_mipmap_image(sk_sp<Image> image) {
    if (!image) return nullptr;
    if constexpr (requires { image->makeRasterImage(nullptr); }) {
        if (auto raster = image->makeRasterImage(nullptr)) {
            image = std::move(raster);
        }
    } else if constexpr (requires { image->makeRasterImage(); }) {
        if (auto raster = image->makeRasterImage()) {
            image = std::move(raster);
        }
    }
    if constexpr (requires { image->withDefaultMipmaps(); }) {
        if (auto mipmapped = image->withDefaultMipmaps()) {
            image = std::move(mipmapped);
        }
    }
    return image;
}

}
