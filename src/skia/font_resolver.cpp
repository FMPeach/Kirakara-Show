#include "font_resolver.hpp"
#include "font_mgr.hpp"
#include "skia_common.hpp"

#include <include/core/SkFontTypes.h>

#include <algorithm>
#include <string_view>
#include <utility>

namespace kirakara::show::skia::detail {
namespace {

std::wstring lower_ascii(std::wstring value) {
    for (auto& ch : value) {
        if (ch >= L'A' && ch <= L'Z') ch = static_cast<wchar_t>(ch + (L'a' - L'A'));
    }
    return value;
}

std::wstring trimmed(std::wstring_view value) {
    const auto first = value.find_first_not_of(L" \t\r\n");
    if (first == std::wstring_view::npos) return {};
    return std::wstring{value.substr(first,
        value.find_last_not_of(L" \t\r\n") - first + 1)};
}

void append_unique(std::vector<std::wstring>& values, std::wstring value) {
    value = trimmed(value);
    if (value.empty()) return;
    const auto lower = lower_ascii(value);
    const bool exists = std::any_of(values.begin(), values.end(),
        [&](const std::wstring& item) { return lower_ascii(item) == lower; });
    if (!exists) values.push_back(std::move(value));
}

std::vector<std::wstring> expanded_families(
        const std::vector<std::wstring>& requested) {
    std::vector<std::wstring> result;
    for (const auto& family : requested) {
        const auto generic = lower_ascii(trimmed(family));
        if (generic == L"sans-serif" || generic == L"system-ui") {
            for (const auto* value : {L"Hiragino Sans", L"PingFang SC",
                    L"Helvetica Neue"}) {
                append_unique(result, value);
            }
        } else if (generic == L"serif") {
            for (const auto* value : {L"Hiragino Mincho ProN", L"Songti SC",
                    L"Times New Roman"}) {
                append_unique(result, value);
            }
        } else if (generic == L"monospace") {
            for (const auto* value : {L"Menlo", L"Osaka", L"Courier New"}) {
                append_unique(result, value);
            }
        } else {
            append_unique(result, family);
        }
    }

    for (const auto* value : {L"Hiragino Sans", L"PingFang SC",
            L"Apple SD Gothic Neo", L"Helvetica Neue"}) {
        append_unique(result, value);
    }
    return result;
}

sk_sp<SkTypeface> match_family(SkFontMgr* mgr, const std::string& family_utf8,
        SkFontStyle style) {
    if (!mgr || family_utf8.empty()) return nullptr;
    return mgr->matchFamilyStyle(family_utf8.c_str(), style);
}

void append_unique_typeface(std::vector<sk_sp<SkTypeface>>& list,
        sk_sp<SkTypeface> typeface) {
    if (!typeface) return;
    const auto id = typeface->uniqueID();
    const bool exists = std::any_of(list.begin(), list.end(),
        [id](const sk_sp<SkTypeface>& existing) {
            return existing && existing->uniqueID() == id;
        });
    if (!exists) list.push_back(std::move(typeface));
}

}

bool FontResolver::initialize(sk_sp<SkFontMgr> font_mgr) {
    font_mgr_ = font_mgr ? std::move(font_mgr) : create_platform_font_mgr();
    cache_.clear();
    return font_mgr_ != nullptr;
}

void FontResolver::reset() {
    cache_.clear();
    font_mgr_.reset();
}

const ResolvedFont& FontResolver::resolve(
        const std::vector<std::wstring>& families, bool additional_bold) {
    std::string lookup_key;
    for (const auto& family : families) {
        const auto clean = trimmed(family);
        if (clean.empty()) continue;
        const auto utf8 = wide_to_utf8(clean);
        lookup_key += std::to_string(utf8.size());
        lookup_key.push_back(':');
        lookup_key += utf8;
        lookup_key.push_back('|');
    }
    lookup_key += additional_bold ? "1" : "0";

    if (const auto found = cache_.find(lookup_key); found != cache_.end()) {
        return *found->second;
    }

    auto resolved = std::make_unique<ResolvedFont>();
    resolved->id = next_id_++;
    resolved->additional_bold = additional_bold;

    const auto expanded = expanded_families(families);
    std::wstring primary_requested;
    for (const auto& family : families) {
        primary_requested = trimmed(family);
        if (!primary_requested.empty()) break;
    }
    if (primary_requested.empty()) {
        primary_requested = !expanded.empty() ? expanded.front() : L"sans-serif";
    }
    resolved->request = parse_font_request(primary_requested);

    const std::string requested_utf8 = wide_to_utf8(resolved->request.requested_name);
    const std::string stripped_utf8 = wide_to_utf8(resolved->request.family_name);

    sk_sp<SkTypeface> primary;
    if (font_mgr_) {
        auto exact_family = match_family(
            font_mgr_.get(), requested_utf8, SkFontStyle::Normal());
        if (exact_family) {
            resolved->request.family_name = resolved->request.requested_name;
            resolved->request.base_weight = 400;
            resolved->request.has_explicit_weight_suffix = false;
            resolved->primary_family_utf8 = requested_utf8;
            resolved->explicit_face = false;
            resolved->layout_weight = requested_layout_weight(400, additional_bold, false);
            resolved->font_style = SkFontStyle(
                resolved->layout_weight,
                SkFontStyle::kNormal_Width,
                SkFontStyle::kUpright_Slant);
            primary = match_family(font_mgr_.get(), requested_utf8, resolved->font_style);
            if (!primary) primary = std::move(exact_family);
        } else if (auto full_face = match_full_face_macos(requested_utf8)) {
            resolved->primary_family_utf8 = requested_utf8;
            resolved->explicit_face = true;
            resolved->request.base_weight = full_face->fontStyle().weight();
            resolved->layout_weight = requested_layout_weight(
                resolved->request.base_weight, additional_bold, true);
            resolved->font_style = full_face->fontStyle();
            primary = std::move(full_face);
        } else if (resolved->request.has_explicit_weight_suffix && !stripped_utf8.empty()) {
            const SkFontStyle suffix_style(
                resolved->request.base_weight,
                SkFontStyle::kNormal_Width,
                SkFontStyle::kUpright_Slant);
            auto stripped = match_family(font_mgr_.get(), stripped_utf8, suffix_style);
            if (stripped) {
                resolved->primary_family_utf8 = stripped_utf8;
                resolved->explicit_face = true;
                resolved->layout_weight = requested_layout_weight(
                    resolved->request.base_weight, additional_bold, true);
                resolved->font_style = suffix_style;
                primary = std::move(stripped);
            }
        }

        if (!primary) {
            const bool keep_explicit = resolved->request.has_explicit_weight_suffix;
            resolved->explicit_face = keep_explicit;
            resolved->layout_weight = requested_layout_weight(
                resolved->request.base_weight, additional_bold, keep_explicit);
            resolved->font_style = SkFontStyle(
                resolved->layout_weight,
                SkFontStyle::kNormal_Width,
                SkFontStyle::kUpright_Slant);
            for (const auto& candidate : expanded) {
                const auto parsed = parse_font_request(candidate);
                const auto full_name = wide_to_utf8(parsed.requested_name);
                auto matched = match_family(font_mgr_.get(), full_name, resolved->font_style);
                if (matched) {
                    resolved->primary_family_utf8 = full_name;
                    primary = std::move(matched);
                    break;
                }
                if (parsed.has_explicit_weight_suffix) {
                    const auto base_name = wide_to_utf8(parsed.family_name);
                    matched = match_family(font_mgr_.get(), base_name, resolved->font_style);
                    if (matched) {
                        resolved->primary_family_utf8 = base_name;
                        primary = std::move(matched);
                        break;
                    }
                }
                if (auto face = match_full_face_macos(full_name)) {
                    resolved->primary_family_utf8 = full_name;
                    primary = std::move(face);
                    break;
                }
            }
        }

        if (!primary) {
            primary = font_mgr_->legacyMakeTypeface(nullptr, resolved->font_style);
        }

        const SkTypefaceID primary_id = primary ? primary->uniqueID() : 0;
        if (primary) {
            append_unique_typeface(resolved->typefaces, std::move(primary));
        }

        for (const auto& candidate : expanded) {
            const auto parsed = parse_font_request(candidate);
            const auto full_name = wide_to_utf8(parsed.requested_name);
            auto matched = match_family(font_mgr_.get(), full_name, resolved->font_style);
            if (!matched && parsed.has_explicit_weight_suffix) {
                matched = match_family(
                    font_mgr_.get(), wide_to_utf8(parsed.family_name), resolved->font_style);
            }
            if (!matched) {
                matched = match_full_face_macos(full_name);
            }
            append_unique_typeface(resolved->typefaces, std::move(matched));
        }

        resolved->cache_key = lookup_key + "|tf" + std::to_string(primary_id)
            + "|w" + std::to_string(resolved->layout_weight)
            + "|ab" + (additional_bold ? "1" : "0");
    } else {
        resolved->cache_key = lookup_key + "|w" + std::to_string(resolved->layout_weight);
    }

    auto* ptr = resolved.get();
    cache_.emplace(std::move(lookup_key), std::move(resolved));
    return *ptr;
}

sk_sp<SkTypeface> FontResolver::typeface_for_char(const ResolvedFont& font,
        SkUnichar codepoint) const {
    if (const auto found = font.char_typeface_cache.find(codepoint);
            found != font.char_typeface_cache.end()) {
        return found->second;
    }

    sk_sp<SkTypeface> chosen;
    for (const auto& typeface : font.typefaces) {
        if (typeface && typeface->unicharToGlyph(codepoint) != 0) {
            chosen = typeface;
            break;
        }
    }

    if (!chosen && font_mgr_) {
        static const char* locales[] = {"zh", "ja"};
        const char* primary = font.primary_family_utf8.empty()
            ? nullptr : font.primary_family_utf8.c_str();
        chosen = font_mgr_->matchFamilyStyleCharacter(
            primary, font.font_style, locales, 2, codepoint);
    }

    if (!chosen && !font.typefaces.empty()) {
        chosen = font.typefaces.front();
    }

    if (font.char_typeface_cache.size() >= 8192) {
        font.char_typeface_cache.clear();
    }
    font.char_typeface_cache.emplace(codepoint, chosen);
    return chosen;
}

bool FontResolver::needs_synthetic_bold(const ResolvedFont& font,
        const sk_sp<SkTypeface>& typeface) const noexcept {
    if (!font.additional_bold || !typeface) return false;
    return typeface->fontStyle().weight() < 600;
}

SkFont FontResolver::make_font(const sk_sp<SkTypeface>& typeface, float size,
        bool embolden) const {
    SkFont font(typeface, size);
    font.setSubpixel(true);
    font.setLinearMetrics(true);
    font.setHinting(SkFontHinting::kNone);
    font.setEdging(SkFont::Edging::kAntiAlias);
    font.setEmbolden(embolden);
    return font;
}

SkFont FontResolver::make_primary_font(const ResolvedFont& font, float size) const {
    sk_sp<SkTypeface> primary = !font.typefaces.empty() ? font.typefaces.front() : nullptr;
    return make_font(primary, size, false);
}

}
