#pragma once

#include <include/core/SkFontMgr.h>
#include <include/core/SkRefCnt.h>
#include <include/core/SkTypeface.h>

#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace kirakara::show::skia::detail {

struct ShapedGlyph {
    sk_sp<SkTypeface> typeface;
    SkGlyphID glyph{};
    float x{};
    float y{};
    float advance{};
};

struct ShapedRunResult {
    std::vector<ShapedGlyph> glyphs;
    float total_advance{};
    bool ok{};
};

sk_sp<SkFontMgr> create_platform_font_mgr();

sk_sp<SkTypeface> match_full_face(const std::string& full_name_utf8);

ShapedRunResult shape_cluster(std::string_view utf8,
    const sk_sp<SkTypeface>& primary_typeface, float size);

std::span<const std::wstring_view> platform_generic_families(
    std::wstring_view generic_family) noexcept;

std::span<const std::wstring_view> platform_default_fallback_families() noexcept;

}
