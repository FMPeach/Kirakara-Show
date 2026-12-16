#include "../font_platform.hpp"

#include <CoreFoundation/CoreFoundation.h>
#include <CoreText/CoreText.h>

#include <include/ports/SkFontMgr_mac_ct.h>
#include <include/ports/SkTypeface_mac.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <vector>

namespace kirakara::show::skia::detail {
namespace {

CFStringRef create_cf_string(std::string_view utf8) {
    return CFStringCreateWithBytes(
        kCFAllocatorDefault,
        reinterpret_cast<const UInt8*>(utf8.data()),
        static_cast<CFIndex>(utf8.size()),
        kCFStringEncodingUTF8,
        false);
}

sk_sp<SkTypeface> match_ct_descriptor_attr(CFStringRef attr_key, CFStringRef attr_value) {
    if (!attr_value) return nullptr;
    const void* keys[] = {attr_key};
    const void* values[] = {attr_value};
    CFDictionaryRef attrs = CFDictionaryCreate(
        kCFAllocatorDefault, keys, values, 1,
        &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    if (!attrs) return nullptr;

    CTFontDescriptorRef desc = CTFontDescriptorCreateWithAttributes(attrs);
    CFRelease(attrs);
    if (!desc) return nullptr;

    const void* mandatory_keys[] = {attr_key};
    CFSetRef mandatory = CFSetCreate(
        kCFAllocatorDefault, mandatory_keys, 1, &kCFTypeSetCallBacks);
    CTFontDescriptorRef matched = CTFontDescriptorCreateMatchingFontDescriptor(desc, mandatory);
    if (mandatory) CFRelease(mandatory);
    CFRelease(desc);
    if (!matched) return nullptr;

    CTFontRef ct_font = CTFontCreateWithFontDescriptor(matched, 0.0, nullptr);
    CFRelease(matched);
    if (!ct_font) return nullptr;

    auto typeface = SkMakeTypefaceFromCTFont(ct_font);
    CFRelease(ct_font);
    return typeface;
}

CTFontRef create_ct_font_from_typeface(const sk_sp<SkTypeface>& typeface, float size) {
    if (typeface) {
        if (CTFontRef existing = SkTypeface_GetCTFontRef(typeface.get())) {
            return CTFontCreateCopyWithAttributes(existing, static_cast<CGFloat>(size), nullptr, nullptr);
        }
    }
    return CTFontCreateUIFontForLanguage(
        kCTFontUIFontSystem, static_cast<CGFloat>(size), nullptr);
}

}

sk_sp<SkFontMgr> create_platform_font_mgr() {
    auto mgr = SkFontMgr_New_CoreText(nullptr);
    return mgr ? mgr : SkFontMgr::RefEmpty();
}

sk_sp<SkTypeface> match_full_face(const std::string& full_name_utf8) {
    if (full_name_utf8.empty()) return nullptr;
    CFStringRef name = create_cf_string(full_name_utf8);
    if (!name) return nullptr;
    auto typeface = match_ct_descriptor_attr(kCTFontNameAttribute, name);
    if (!typeface) {
        typeface = match_ct_descriptor_attr(kCTFontDisplayNameAttribute, name);
    }
    CFRelease(name);
    return typeface;
}

ShapedRunResult shape_cluster(std::string_view utf8,
        const sk_sp<SkTypeface>& primary_typeface, float size) {
    ShapedRunResult result;
    if (utf8.empty() || size <= 0.0F) return result;

    CFStringRef text = create_cf_string(utf8);
    if (!text) return result;
    CTFontRef base_font = create_ct_font_from_typeface(primary_typeface, size);
    if (!base_font) {
        CFRelease(text);
        return result;
    }

    const void* keys[] = {kCTFontAttributeName};
    const void* values[] = {base_font};
    CFDictionaryRef attrs = CFDictionaryCreate(
        kCFAllocatorDefault, keys, values, 1,
        &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    if (!attrs) {
        CFRelease(base_font);
        CFRelease(text);
        return result;
    }

    CFAttributedStringRef attr_str = CFAttributedStringCreate(
        kCFAllocatorDefault, text, attrs);
    CFRelease(attrs);
    CFRelease(base_font);
    CFRelease(text);
    if (!attr_str) return result;

    CTLineRef line = CTLineCreateWithAttributedString(attr_str);
    CFRelease(attr_str);
    if (!line) return result;

    CFArrayRef runs = CTLineGetGlyphRuns(line);
    const CFIndex run_count = runs ? CFArrayGetCount(runs) : 0;
    double line_width = CTLineGetTypographicBounds(line, nullptr, nullptr, nullptr);
    result.total_advance = static_cast<float>(std::max(0.0, line_width));

    for (CFIndex r = 0; r < run_count; ++r) {
        auto run = static_cast<CTRunRef>(CFArrayGetValueAtIndex(runs, r));
        const CFIndex glyph_count = CTRunGetGlyphCount(run);
        if (glyph_count <= 0) continue;

        CFDictionaryRef run_attrs = CTRunGetAttributes(run);
        CTFontRef run_font = run_attrs
            ? static_cast<CTFontRef>(CFDictionaryGetValue(run_attrs, kCTFontAttributeName))
            : nullptr;
        sk_sp<SkTypeface> run_typeface = run_font
            ? SkMakeTypefaceFromCTFont(run_font) : primary_typeface;
        if (!run_typeface) continue;

        std::vector<CGGlyph> glyphs(static_cast<std::size_t>(glyph_count));
        std::vector<CGPoint> positions(static_cast<std::size_t>(glyph_count));
        std::vector<CGSize> advances(static_cast<std::size_t>(glyph_count));
        const CFRange range = CFRangeMake(0, glyph_count);
        CTRunGetGlyphs(run, range, glyphs.data());
        CTRunGetPositions(run, range, positions.data());
        CTRunGetAdvances(run, range, advances.data());

        for (CFIndex i = 0; i < glyph_count; ++i) {
            const auto idx = static_cast<std::size_t>(i);
            result.glyphs.push_back(ShapedGlyph{
                run_typeface,
                static_cast<SkGlyphID>(glyphs[idx]),
                static_cast<float>(positions[idx].x),
                static_cast<float>(-positions[idx].y),
                static_cast<float>(advances[idx].width),
            });
        }
    }

    CFRelease(line);
    result.ok = true;
    return result;
}

std::span<const std::wstring_view> platform_generic_families(
        std::wstring_view generic_family) noexcept {
    static constexpr std::array<std::wstring_view, 3> kSansSerif{
        L"Hiragino Sans", L"PingFang SC", L"Helvetica Neue",
    };
    static constexpr std::array<std::wstring_view, 3> kSerif{
        L"Hiragino Mincho ProN", L"Songti SC", L"Times New Roman",
    };
    static constexpr std::array<std::wstring_view, 4> kMonospace{
        L"Cascadia Mono", L"Consolas", L"Courier New", L"Menlo",
    };
    if (generic_family == L"sans-serif" || generic_family == L"system-ui") {
        return kSansSerif;
    }
    if (generic_family == L"serif") {
        return kSerif;
    }
    if (generic_family == L"monospace") {
        return kMonospace;
    }
    return {};
}

std::span<const std::wstring_view> platform_default_fallback_families() noexcept {
    static constexpr std::array<std::wstring_view, 4> kDefaults{
        L"Hiragino Sans", L"PingFang SC", L"Apple SD Gothic Neo", L"Helvetica Neue",
    };
    return kDefaults;
}

}
