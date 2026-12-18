#include "../apps/show_host_android/stage/stage.hpp"
#include "font_platform.hpp"
#include "../apps/show_host_shared/overlay/hud_text.hpp"
#include <include/core/SkString.h>

#include <include/core/SkCanvas.h>
#include <include/core/SkSurface.h>

#include <algorithm>
#include <chrono>
#include <fstream>
#include <iostream>
#include <iterator>
#include <vector>

using namespace kirakara::show;

int main(int argc, char** argv) {
    if (argc != 5 && argc != 6) {
        std::cerr << "show_android_frame source.krl seconds height output.rgba [test-font-directory]\n";
        return 1;
    }
    std::ifstream source(argv[1], std::ios::binary);
    const std::string text((std::istreambuf_iterator<char>(source)), {});
    const auto seconds = std::stod(argv[2]);
    const int height = std::stoi(argv[3]), width = height * 16 / 9;
    if (text.empty() || (height != 720 && height != 1080)) return 2;
    auto mgr = skia::detail::create_platform_font_mgr();
    auto face = mgr->matchFamilyStyle("sans-serif", SkFontStyle::Normal());
    if (!face) return 3;
    for (auto sample : {"ryoku", "ば", "字幕", "ｶﾅ", "かな"}) {
        auto run = skia::detail::shape_cluster(sample, face, 22);
        if (!run.ok || !(run.total_advance > 0) ||
            std::any_of(run.glyphs.begin(), run.glyphs.end(), [](auto& g) { return !g.glyph; })) {
            std::cerr << "Missing glyph in " << sample << '\n';
            return 4;
        }
    }
    std::vector<uint32_t> pixels(width * height);
    auto surface = SkSurfaces::WrapPixels(
        SkImageInfo::Make(width, height, kRGBA_8888_SkColorType, kPremul_SkAlphaType),
        pixels.data(), width * 4);
    android::Stage stage;
    const auto fonts = argc == 6 ? skia::load_font_directory(argv[5]) : nullptr;
    if (argc == 6) {
        skia::detail::FontResolver resolver;
        if (!fonts || !resolver.initialize(mgr, fonts)) return 10;
        struct Case { const wchar_t* request; const char* family; int weight; };
        const Case cases[]{{L"Noto Sans JP Medium", "Noto Sans JP", 500},
                           {L"Noto Serif JP", "Noto Serif JP", 700},
                           {L"MotoyaLMaru W3 Mono", "Kosugi Maru", 400}};
        for (const auto& test : cases) {
            const auto& resolved = resolver.resolve({test.request}, true);
            auto typeface = resolver.typeface_for_char(resolved, U'歌');
            if (!typeface || !typeface->unicharToGlyph(U'歌')) return 11;
            SkString family;
            typeface->getFamilyName(&family);
            std::cout << family.c_str() << " weight=" << typeface->fontStyle().weight() << '\n';
            if (!family.startsWith(test.family) || typeface->fontStyle().weight() != test.weight) return 12;
        }
        const auto hud = host::detail::layout_hud_text(resolver, {}, L"扫码点歌", 26, 500);
        if (hud.glyphs.size() != 4) return 13;
        for (const auto& glyph : hud.glyphs) {
            SkString family;
            glyph.font.getTypeface()->getFamilyName(&family);
            if (!glyph.glyph || !family.startsWith("Noto Sans SC")) return 14;
        }
        std::cout << "HUD: Noto Sans SC\n";
    }
    if (!surface || !stage.load(text, fonts)) return 5;
    std::vector<uint32_t> first;
    for (int pass = 0; pass < 2; ++pass) {
        std::fill(pixels.begin(), pixels.end(), 0);
        const auto start = std::chrono::steady_clock::now();
        if (!stage.draw(surface->getCanvas(), width, height, seconds)) return 6;
        const auto elapsed = std::chrono::steady_clock::now() - start;
        std::cout << (pass ? "warm" : "cold") << "_us="
                  << std::chrono::duration_cast<std::chrono::microseconds>(elapsed).count() << ' ';
        if (!pass) first = pixels;
        else if (first != pixels) return 7;
    }
    auto covered = std::count_if(pixels.begin(), pixels.end(), [](auto px){ return px >> 24; });
    std::cout << "covered=" << covered << '\n';
    if (covered == 0) return 8;
    std::ofstream file(argv[4], std::ios::binary);
    file.write(reinterpret_cast<const char*>(pixels.data()), pixels.size() * 4);
    return file ? 0 : 9;
}
