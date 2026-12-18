#include "font_resolver.hpp"
#include "font_platform.hpp"
#include "skia_common.hpp"
#include "../font_directory.hpp"

#include <include/core/SkFontParameters.h>
#include <include/core/SkFontTypes.h>
#include <include/core/SkString.h>

#include <algorithm>
#include <mutex>
#include <string_view>
#include <utility>

namespace kirakara::show::skia {
namespace {

std::wstring lower_ascii(std::wstring value) {
    for (auto& ch : value) {
        if (ch >= L'A' && ch <= L'Z') ch = static_cast<wchar_t>(ch + (L'a' - L'A'));
    }
    return value;
}

} // namespace

// Faces belong to the host, not to a single song. Preloading and painting may
// request the same variation concurrently. No lookup occurs on a glyph cache hit.
class FontDirectory {
    using Coordinate = SkFontArguments::VariationPosition::Coordinate;
    struct Face {
        sk_sp<SkTypeface> base;
        int min_weight, max_weight;
        mutable std::unordered_map<int, sk_sp<SkTypeface>> instances;
    };
    std::unordered_map<std::wstring, std::vector<Face>> families_;
    mutable std::mutex mutex_;

public:
    void add(sk_sp<SkTypeface> face) {
        if (!face) return;
        SkString name;
        face->getFamilyName(&name);
        if (name.isEmpty()) return;
        const auto chars = detail::decode_utf8_codepoints(name.c_str());
        auto family = lower_ascii(std::wstring(chars.begin(), chars.end()));
        int low = face->fontStyle().weight(), high = low;
        const int count = face->getVariationDesignParameters({});
        if (count > 0) {
            std::vector<SkFontParameters::Variation::Axis> axes(count);
            if (face->getVariationDesignParameters({axes.data(), axes.size()}) == count) {
                for (const auto& axis : axes) {
                    if (axis.tag != Coordinate::wght || axis.min > axis.max) continue;
                    low = static_cast<int>(axis.min);
                    high = static_cast<int>(axis.max);
                    // Some backends expose the default named instance, e.g. JP Thin.
                    const auto parsed = parse_font_request(family);
                    if (parsed.has_explicit_weight_suffix && parsed.base_weight == axis.def)
                        family = parsed.family_name;
                    break;
                }
            }
        }
        families_[family].push_back({std::move(face), low, high, {}});
    }

    bool empty() const { return families_.empty(); }

    sk_sp<SkTypeface> match(const FontRequest& request, int weight,
                            detail::ResolvedFont* primary = nullptr) const {
        const auto name = lower_ascii(request.requested_name);
        auto found = families_.find(name);
        bool explicit_face = false;
        if (found == families_.end() && request.has_explicit_weight_suffix) {
            found = families_.find(lower_ascii(request.family_name));
            explicit_face = true;
            if (primary) weight = request.base_weight;
        }
        if (found == families_.end() && show::detail::kosugi_maru_alias(name))
            found = families_.find(L"kosugi maru");
        if (found == families_.end() && name.ends_with(L" bold")) {
            found = families_.find(name.substr(0, name.size() - 5));
            // Only accept a real 700 instance as a full Bold face.
            if (found == families_.end() || std::none_of(found->second.begin(), found->second.end(),
                    [](const Face& f) { return f.min_weight <= 700 && f.max_weight >= 700; })) return {};
            explicit_face = true;
            weight = 700;
        }
        if (found == families_.end()) return {};
        auto distance = [weight](const Face& f) {
            return std::abs(weight - std::clamp(weight, f.min_weight, f.max_weight));
        };
        const auto& faces = found->second;
        const auto& face = *std::min_element(faces.begin(), faces.end(),
            [&](const Face& a, const Face& b) { return distance(a) < distance(b); });
        auto result = face.base;
        if (face.min_weight < face.max_weight) {
            const int value = std::clamp(weight, face.min_weight, face.max_weight);
            std::lock_guard lock(mutex_);
            auto& instance = face.instances[value];
            if (!instance) {
                const Coordinate axis{Coordinate::wght, static_cast<float>(value)};
                instance = face.base->makeClone(SkFontArguments().setVariationDesignPosition({&axis, 1}));
                if (!instance) return {};
            }
            result = instance;
        }
        if (primary) {
            primary->request.base_weight = explicit_face ? weight : 400;
            if (!explicit_face) primary->request.has_explicit_weight_suffix = false;
            primary->explicit_face = explicit_face;
            primary->layout_weight = weight;
            primary->font_style = SkFontStyle(weight, SkFontStyle::kNormal_Width, SkFontStyle::kUpright_Slant);
            SkString family;
            result->getFamilyName(&family);
            primary->primary_family_utf8 = family.c_str();
        }
        return result;
    }
};

FontCollection load_font_directory(const std::string& directory) {
    const auto files = show::detail::font_files(directory);
    if (files.empty()) return {};
    auto manager = detail::create_platform_font_mgr();
    if (!manager) return {};
    auto fonts = std::make_shared<FontDirectory>();
    for (const auto& path : files) fonts->add(manager->makeFromFile(path.c_str()));
    return fonts->empty() ? nullptr : fonts;
}

} // namespace kirakara::show::skia

namespace kirakara::show::skia::detail {
namespace {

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
        const auto mapped = platform_generic_families(generic);
        if (!mapped.empty()) {
            for (const auto value : mapped) {
                append_unique(result, std::wstring{value});
            }
        } else {
            append_unique(result, family);
        }
    }

    for (const auto value : platform_default_fallback_families()) {
        append_unique(result, std::wstring{value});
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

bool FontResolver::initialize(sk_sp<SkFontMgr> font_mgr, FontCollection fonts) {
    fonts_ = std::move(fonts);
    font_mgr_ = font_mgr ? std::move(font_mgr) : create_platform_font_mgr();
    cache_.clear();
    return font_mgr_ != nullptr;
}

void FontResolver::reset() {
    cache_.clear();
    fonts_.reset();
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
    if (fonts_)
        primary = fonts_->match(resolved->request, requested_layout_weight(400, additional_bold, false),
                                resolved.get());
    if (font_mgr_ && !primary) {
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
        } else if (auto full_face = match_full_face(requested_utf8)) {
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
                auto matched = fonts_ ? fonts_->match(parsed, resolved->layout_weight) : nullptr;
                if (!matched) matched = match_family(font_mgr_.get(), full_name, resolved->font_style);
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
                if (auto face = match_full_face(full_name)) {
                    resolved->primary_family_utf8 = full_name;
                    primary = std::move(face);
                    break;
                }
            }
        }

        if (!primary) {
            primary = font_mgr_->legacyMakeTypeface(nullptr, resolved->font_style);
        }
    }
    if (font_mgr_) {
        const SkTypefaceID primary_id = primary ? primary->uniqueID() : 0;
        if (primary) {
            append_unique_typeface(resolved->typefaces, std::move(primary));
        }

        for (const auto& candidate : expanded) {
            const auto parsed = parse_font_request(candidate);
            const auto full_name = wide_to_utf8(parsed.requested_name);
            auto matched = fonts_ ? fonts_->match(parsed, resolved->layout_weight) : nullptr;
            if (!matched) matched = match_family(font_mgr_.get(), full_name, resolved->font_style);
            if (!matched && parsed.has_explicit_weight_suffix) {
                matched = match_family(
                    font_mgr_.get(), wide_to_utf8(parsed.family_name), resolved->font_style);
            }
            if (!matched) {
                matched = match_full_face(full_name);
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
