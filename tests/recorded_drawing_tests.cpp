#include "kirakara/show/project_parser.hpp"
#include "kirakara/show/timeline.hpp"
#include "kirakara/show/win32/d3d11_texture_surface.hpp"
#include "kirakara/show/win32/lyric_renderer.hpp"
#include "kirakara/show/win32/song_title_renderer.hpp"
#include "kirakara/show/win32/recorded_drawing.hpp"
#include "kirakara/show/win32/program_region.hpp"
#include "overlay_test_fixture.h"

#include <windows.h>
#include <d2d1_1.h>
#include <d3d11.h>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <regex>
#include <string>

using namespace kirakara::show;
using namespace kirakara::show::win32;
namespace {
void expect(bool condition, const char* message) {
    if (condition) return;
    std::cerr << "FAIL: " << message << '\n'; std::exit(1);
}
std::wstring env(const wchar_t* key) {
    const auto size = GetEnvironmentVariableW(key, nullptr, 0);
    if (!size) return {};
    std::wstring result(size, L'\0');
    result.resize(GetEnvironmentVariableW(key, result.data(), size));
    return result;
}
void run(const ProjectParseResult& project, bool benchmark) {
    D3D11TextureSurface surface, plane, tile;
    const auto device=layer_test_device();
    expect(device?surface.resize_on_device(device.Get(),1920,1080):surface.resize(1920,1080), "surface");
    expect(plane.resize_shared_in_resource_domain(surface,1920,1080), "plane prototype");
    expect(tile.resize_shared_in_resource_domain(surface,500,360), "regional prototype");
    LyricRenderer lyric; SongTitleRenderer title;
    expect(lyric.initialize() && title.initialize(), "renderers");
    lyric.set_font_families(project.config.font_families);
    const auto paint = [&](D3D11TextureSurface& target, Seconds time) {
        expect(lyric.attach_target({RenderTargetKind::direct2d_render_target,
            target.native_render_target(),1920,1080}), "attach lyric canvas");
        expect(title.attach_native_target(target.native_render_target(),1920,1080), "attach title canvas");
        expect(title.render(project.config.song_title,time,project.config.engine.fade_duration), "title");
        expect(lyric.render_overlay(project.document,time,project.config.engine,project.config.style), "lyric");
    };
    const auto clear = [](D3D11TextureSurface& target) {
        target.begin_draw(); target.clear({.1F,.2F,.3F,1});
        expect(target.end_draw(), "clear");
    };
    RecordedDrawing recording;
    for (const auto time : {1.0,5.0,15.0,30.0,60.0,90.0}) {
        clear(surface); paint(surface,time); surface.flush_d2d();
        const auto direct = surface.read_rgba8();
        clear(surface);
        expect(recording.begin(surface.native_render_target()), "begin recording");
        paint(surface,time);
        expect(recording.finish(), "finish recording");
        expect(recording.draw(surface.native_render_target()), "replay");
        surface.flush_d2d();
        const auto replayed = surface.read_rgba8();
        std::size_t mismatches{}; int maximum{};
        for (std::size_t i=0;i<direct.size();++i) {
            const auto delta=std::abs(int(direct[i])-int(replayed[i]));
            maximum=std::max(maximum,delta); mismatches+=delta>1;
        }
        std::cout << "time="<<time<<" mismatches="<<mismatches<<" max="<<maximum<<'\n';
        expect(!mismatches, "recorded output preserves glyph positions and alpha");
        ProgramRegion region;
        const PixelRect rect{1370,40,500,360};
        expect(region.compose(surface, {.destination={0,0,1920,1080},
            .clear_color={.1F,.2F,.3F,1}},recording,rect,nullptr,nullptr), "regional replay");
        ID3D11DeviceContext* copy{};
        static_cast<ID3D11Device*>(surface.native_d3d_device())->GetImmediateContext(&copy);
        copy->CopyResource(static_cast<ID3D11Texture2D*>(tile.native_texture()),
            static_cast<ID3D11Texture2D*>(region.texture()));
        copy->Release();
        const auto patch=tile.read_rgba8();
        for (std::uint32_t y=0;y<rect.height;++y) for(std::uint32_t x=0;x<rect.width;++x) {
            const auto src=(std::size_t(y+rect.y)*1920+x+rect.x)*4;
            const auto dst=(std::size_t(y)*rect.width+x)*4;
            for (int c=0;c<4;++c) expect(std::abs(int(direct[src+c])-int(patch[dst+c]))<=1,
                "regional output equals the corresponding clean full-frame pixels");
        }
    }
    {
        const auto time=project.document.lines.front().start_time+.1;
        auto faded=evaluate_frame(project.document,time,project.config.engine);
        for(std::size_t i=0;i<faded.has_line.size();++i) if(faded.has_line[i]) faded.slots[i].opacity=.37;
        const auto paint_faded=[&] {
            expect(lyric.attach_target({RenderTargetKind::direct2d_render_target,
                surface.native_render_target(),1920,1080})&&lyric.render_overlay_frame(project.document,
                    faded,time,project.config.engine,project.config.style),"fractional program opacity");
        };
        clear(surface);paint_faded();surface.flush_d2d();const auto direct=surface.read_rgba8();
        clear(surface);expect(recording.begin(surface.native_render_target()),"faded recording");
        paint_faded();expect(recording.finish()&&recording.draw(surface.native_render_target()),"faded replay");
        surface.flush_d2d();const auto replay=surface.read_rgba8();
        for(std::size_t i=0;i<direct.size();++i) expect(std::abs(int(direct[i])-int(replay[i]))<=1,
            "opacity layer keeps premultiplied text edges unchanged");
    }
    expect(!recording.begin(nullptr), "invalid begin");
    expect(recording.begin(surface.native_render_target()), "cancellable begin");
    recording.cancel();
    expect(recording.valid(), "cancel keeps previous complete drawing");
    if (!benchmark) return;

    // Test-only benchmark. Synchronize once per batch to bound queued work;
    // production rendering adds neither readbacks nor GPU waits.
    auto* output=static_cast<ID2D1DeviceContext*>(surface.native_render_target());
    ID2D1Bitmap1* image{};
    expect(SUCCEEDED(output->CreateBitmapFromDxgiSurface(
        static_cast<IDXGISurface*>(plane.native_dxgi_surface()),nullptr,&image)), "plane sampling view");
    const auto duration_env=env(L"KIRAKARA_LAYER_BENCH_SECONDS");
    const auto seconds=duration_env.empty()?2.0:std::stod(duration_env);
    for (int mode=0;mode<3;++mode) {
        std::size_t frames{};
        const auto start=std::chrono::steady_clock::now();
        do {
            for (int i=0;i<30;++i,++frames) {
                const auto time=30.0 + (frames%1800)/60.0;
                clear(surface);
                if (mode==0) paint(surface,time);
                else if (mode==1) {
                    expect(recording.begin(surface.native_render_target()), "bench record");
                    paint(surface,time); expect(recording.finish(), "bench finish");
                    expect(recording.draw(surface.native_render_target()), "bench draw");
                    auto* regional=static_cast<ID2D1DeviceContext*>(tile.native_render_target());
                    clear(tile);
                    regional->SetTransform(D2D1::Matrix3x2F::Translation(-1370,-40));
                    expect(recording.draw(regional), "clipped replay");
                    regional->SetTransform(D2D1::Matrix3x2F::Identity());
                    tile.flush_d2d();
                } else {
                    plane.begin_draw(); plane.clear({0,0,0,0}); expect(plane.end_draw(), "clear plane");
                    paint(plane,time); plane.flush_d2d();
                    output->BeginDraw(); output->DrawImage(image); expect(SUCCEEDED(output->EndDraw()), "plane compose");
                }
                surface.flush_d2d();
            }
            expect(surface.synchronize(), "bound diagnostic queue");
        } while(std::chrono::duration<double>(std::chrono::steady_clock::now()-start).count()<seconds);
        const auto ms=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-start).count();
        std::cout<<"mode="<<mode<<" frames="<<frames<<" elapsed_ms="<<ms<<" mean_ms="<<ms/frames<<'\n';
    }
    image->Release();
}
}
int main() {
    expect(SUCCEEDED(CoInitializeEx(nullptr,COINIT_MULTITHREADED)), "COM");
    const auto path=env(L"KIRAKARA_LAYER_TEST_KRL");
    auto project=parse_project_text("[00:00.00]alpha beta gamma\n[00:10.00]second line\n[00:20.00]third line");
    if (!path.empty()) {
        std::ifstream input(std::filesystem::path(path),std::ios::binary);
        expect(bool(input), "open external fixture");
        const std::string text(std::istreambuf_iterator<char>(input),{});
        project=parse_project_text(text);
        if (!project.config_valid && !env(L"KIRAKARA_LAYER_NORMALIZE_FIXTURE").empty()) {
            // Explicit diagnostic option, confined to this test process.
            // The original fixture and production parser remain unchanged.
            project=parse_project_text(std::regex_replace(text,std::regex(",([\\r\\n\\t ]*[}\\]])"),"$1"));
            std::cout<<"test-only trailing-comma normalization applied\n";
        }
        std::cout<<"lines="<<project.document.lines.size()<<" config_valid="<<project.config_valid<<'\n';
        for (const auto& warning:project.warnings) std::cout<<warning<<'\n';
        expect(project.config_valid && !project.document.lines.empty(), "parse external fixture");
    }
    run(project,!env(L"KIRAKARA_LAYER_BENCH_SECONDS").empty());
    CoUninitialize();
    std::cout<<"recorded drawing tests passed\n";
}
