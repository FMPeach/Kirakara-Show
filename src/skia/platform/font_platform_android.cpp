#include "../font_platform.hpp"

#include <include/core/SkFont.h>
#include <include/core/SkString.h>
#include <include/ports/SkFontMgr_android.h>
#include <include/ports/SkFontScanner_FreeType.h>
#include <modules/skshaper/include/SkShaper.h>

#include <array>
#include <limits>
#include <unordered_map>

namespace kirakara::show::skia::detail {
namespace {

class Cluster final : public SkShaper::RunHandler {
public:
    ShapedRunResult result;

    void beginLine() override {}
    void runInfo(const RunInfo&) override {}
    void commitRunInfo() override {}
    void commitLine() override {}

    Buffer runBuffer(const RunInfo& run) override {
        ids.resize(run.glyphCount);
        points.resize(ids.size() + 1);
        offsets.resize(ids.size());
        return {ids.data(), points.data(), offsets.data(), nullptr, {result.total_advance, 0}};
    }

    void commitRunBuffer(const RunInfo& run) override {
        result.total_advance += run.fAdvance.x();
        points.back() = {result.total_advance, 0};
        for (size_t i = 0; i < ids.size(); ++i) {
            const auto point = points[i] + offsets[i];
            result.glyphs.push_back({run.fFont.refTypeface(), ids[i], point.x(), point.y(),
                                     points[i + 1].x() - points[i].x()});
        }
    }

private:
    std::vector<SkGlyphID> ids;
    std::vector<SkPoint> points, offsets;
};

using FaceIndex = std::unordered_map<std::string, sk_sp<SkTypeface>>;

// Only consulted for a full face name after the exact family lookup failed.
FaceIndex build_face_index() {
    FaceIndex result;
    auto manager = create_platform_font_mgr();
    for (int i = 0; i < manager->countFamilies(); ++i) {
        const auto styles = manager->createStyleSet(i);
        if (!styles) continue;
        for (int j = 0; j < styles->count(); ++j) {
            auto face = styles->createTypeface(j);
            if (!face) continue;
            SkString family, name;
            if (face->getPostScriptName(&name)) result.try_emplace(name.c_str(), face);
            face->getFamilyName(&family);
            SkFontStyle style;
            styles->getStyle(j, &style, &name);
            if (!name.isEmpty()) result.try_emplace(
                std::string(family.c_str()) + " " + name.c_str(), face);
        }
    }
    return result;
}

} // namespace

sk_sp<SkFontMgr> create_platform_font_mgr() {
    static const auto manager = SkFontMgr_New_Android(nullptr, SkFontScanner_Make_FreeType());
    return manager ? manager : SkFontMgr::RefEmpty();
}

sk_sp<SkTypeface> match_full_face(const std::string& full_name) {
    static const auto index = build_face_index();
    const auto found = index.find(full_name);
    return found != index.end() ? found->second : nullptr;
}

ShapedRunResult shape_cluster(std::string_view text, const sk_sp<SkTypeface>& primary, float size) {
    if (!primary || text.empty() || !(size > 0)) return {};
    thread_local auto shaper = SkShaper::Make(create_platform_font_mgr());
    if (!shaper) return {};
    SkFont font(primary, size);
    font.setSubpixel(true);
    font.setHinting(SkFontHinting::kNone);
    Cluster cluster;
    shaper->shape(text.data(), text.size(), font, true,
                  std::numeric_limits<float>::max(), &cluster);
    cluster.result.ok = !cluster.result.glyphs.empty();
    return std::move(cluster.result);
}

std::span<const std::wstring_view> platform_generic_families(std::wstring_view name) noexcept {
    static constexpr std::wstring_view sans[] = {L"sans-serif", L"Roboto"};
    static constexpr std::wstring_view serif[] = {L"serif", L"Noto Serif"};
    static constexpr std::wstring_view mono[] = {L"monospace", L"Droid Sans Mono"};
    if (name == L"sans-serif" || name == L"system-ui") return sans;
    if (name == L"serif") return serif;
    if (name == L"monospace") return mono;
    return {};
}

std::span<const std::wstring_view> platform_default_fallback_families() noexcept {
    static constexpr std::wstring_view defaults[] = {
        L"sans-serif", L"Noto Sans CJK JP", L"Noto Sans CJK SC", L"Noto Color Emoji"};
    return defaults;
}

} // namespace kirakara::show::skia::detail
