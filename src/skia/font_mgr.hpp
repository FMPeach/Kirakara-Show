#pragma once

#include <include/core/SkFontMgr.h>
#include <include/core/SkRefCnt.h>
#include <include/core/SkTypeface.h>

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

sk_sp<SkTypeface> match_full_face_macos(const std::string& full_name_utf8);

ShapedRunResult shape_cluster_macos(std::string_view utf8,
    const sk_sp<SkTypeface>& primary_typeface, float size);

}
