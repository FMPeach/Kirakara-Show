#pragma once

#include "kirakara/show/font_request.hpp"
#include "kirakara/show/skia/font_directory.hpp"

#include <include/core/SkFont.h>
#include <include/core/SkFontMgr.h>
#include <include/core/SkFontStyle.h>
#include <include/core/SkRefCnt.h>
#include <include/core/SkTypeface.h>

#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace kirakara::show::skia::detail {

struct ResolvedFont {
    std::uint64_t id{};
    FontRequest request;
    std::string primary_family_utf8;
    std::vector<sk_sp<SkTypeface>> typefaces;
    SkFontStyle font_style{SkFontStyle::Normal()};
    int layout_weight{400};
    bool explicit_face{};
    bool additional_bold{};
    std::string cache_key;
    mutable std::unordered_map<SkUnichar, sk_sp<SkTypeface>> char_typeface_cache;
};

class FontResolver {
public:
    FontResolver() = default;
    ~FontResolver() = default;
    FontResolver(const FontResolver&) = delete;
    FontResolver& operator=(const FontResolver&) = delete;

    bool initialize(sk_sp<SkFontMgr> font_mgr = nullptr, FontCollection fonts = {});
    const FontCollection& private_fonts() const noexcept { return fonts_; }
    void reset();

    const ResolvedFont& resolve(const std::vector<std::wstring>& families,
        bool additional_bold);

    sk_sp<SkTypeface> typeface_for_char(const ResolvedFont& font,
        SkUnichar codepoint) const;

    bool needs_synthetic_bold(const ResolvedFont& font,
        const sk_sp<SkTypeface>& typeface) const noexcept;

    SkFont make_font(const sk_sp<SkTypeface>& typeface, float size,
        bool embolden = false) const;

    SkFont make_primary_font(const ResolvedFont& font, float size) const;

private:
    sk_sp<SkFontMgr> font_mgr_;
    FontCollection fonts_;
    std::uint64_t next_id_{1};
    std::unordered_map<std::string, std::unique_ptr<ResolvedFont>> cache_;
};

}
