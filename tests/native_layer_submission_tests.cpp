#include "overlay_test_fixture.h"
#include "../apps/show_host/overlay/host_hud_blitter.h"
#include "../apps/show_host/stage/native_stage_preview_compositor.h"
#include "kirakara/show/win32/lyric_renderer.hpp"
#include "kirakara/show/win32/song_title_renderer.hpp"
#include "kirakara/show/win32/unified_stage_renderer.hpp"

#include <dcomp.h>
#include <algorithm>
#include <array>
#include <cstdlib>
#include <iostream>

using namespace kirakara::show;
using namespace kirakara::show::win32;
using Microsoft::WRL::ComPtr;

namespace {
void check(bool value, const char* message) {
    if (!value) throw std::runtime_error(message);
}
void fill(D3D11TextureSurface& target, Color color) {
    target.begin_draw(); target.clear(color);
    check(target.end_draw(), "fill texture"); target.flush_d2d();
}
std::vector<std::uint8_t> read_region(ID3D11Device* device,
        ID3D11DeviceContext* context, ID3D11Texture2D* texture,
        POINT origin, UINT width, UINT height, UINT subresource) {
    D3D11_TEXTURE2D_DESC desc{}; texture->GetDesc(&desc);
    desc.Width = width; desc.Height = height; desc.ArraySize = desc.MipLevels = 1;
    desc.BindFlags = desc.MiscFlags = 0;
    desc.Usage = D3D11_USAGE_STAGING; desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ComPtr<ID3D11Texture2D> staging;
    check(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &staging)), "test readback allocation");
    const D3D11_BOX box{UINT(origin.x), UINT(origin.y), 0,
        UINT(origin.x) + width, UINT(origin.y) + height, 1};
    context->CopySubresourceRegion(staging.Get(), 0, 0, 0, 0, texture, subresource, &box);
    D3D11_MAPPED_SUBRESOURCE map{};
    check(SUCCEEDED(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &map)), "test readback Map");
    std::vector<std::uint8_t> pixels(std::size_t(width) * height * 4);
    for (UINT y = 0; y < height; ++y)
        std::copy_n(static_cast<const std::uint8_t*>(map.pData) + y * map.RowPitch,
            width * 4, pixels.data() + std::size_t(y) * width * 4);
    context->Unmap(staging.Get(), 0);
    return pixels;
}
void transfer(IDCompositionSurface* surface, D3D11TextureSurface& source,
        const RECT& rect) {
    ComPtr<IDXGISurface> destination; POINT offset{};
    check(SUCCEEDED(surface->BeginDraw(&rect, IID_PPV_ARGS(&destination), &offset)), "DComp BeginDraw");
    ComPtr<ID3D11Texture2D> texture;
    ComPtr<IDXGISurface2> surface2;
    UINT subresource{};
    auto resource = destination.As(&surface2);
    if (SUCCEEDED(resource)) resource = surface2->GetResource(IID_PPV_ARGS(&texture), &subresource);
    if (FAILED(resource)) { surface->EndDraw(); throw std::runtime_error("update resource"); }
    auto* device = static_cast<ID3D11Device*>(source.native_d3d_device());
    ComPtr<ID3D11DeviceContext> context; device->GetImmediateContext(&context);
    const D3D11_BOX box{UINT(rect.left), UINT(rect.top), 0, UINT(rect.right), UINT(rect.bottom), 1};
    context->CopySubresourceRegion(texture.Get(), subresource, UINT(offset.x), UINT(offset.y), 0,
        static_cast<ID3D11Texture2D*>(source.native_texture()), 0, &box);
    // Readback belongs only to this diagnostic. Production never maps a surface.
    const auto actual = read_region(device, context.Get(), texture.Get(), offset,
        rect.right - rect.left, rect.bottom - rect.top, subresource);
    std::vector<std::uint8_t> original(std::size_t(source.width()) * source.height() * 4);
    check(source.read_bgra8_into(original.data()), "source pixels");
    const auto pitch = std::size_t(rect.right - rect.left) * 4;
    for (LONG y = rect.top; y < rect.bottom; ++y)
        check(std::equal(actual.data() + (y - rect.top) * pitch,
                actual.data() + (y - rect.top + 1) * pitch,
                original.data() + (std::size_t(y) * source.width() + rect.left) * 4),
            "full and partial transfer honor returned offset");
    check(SUCCEEDED(surface->EndDraw()), "DComp EndDraw");
}
void submission(ID3D11Device* selected) {
    constexpr UINT width = 384, height = 216;
    D3D11TextureSurface source;
    check(selected ? source.resize_on_device(selected, width, height) : source.resize(width, height), "source");
    fill(source, {.1F, .3F, .7F, 1});
    check(source.clear_rect(7, 11, 91, 63, {.7F, .2F, .1F, 1}), "corner marker");
    source.flush_d2d();
    auto* device = static_cast<ID3D11Device*>(source.native_d3d_device());
    ComPtr<IDXGIDevice> dxgi;
    check(SUCCEEDED(device->QueryInterface(IID_PPV_ARGS(&dxgi))), "DXGI");
    ComPtr<IDCompositionDevice> composition;
    check(SUCCEEDED(DCompositionCreateDevice(dxgi.Get(), IID_PPV_ARGS(&composition))), "DComp device");
    ComPtr<IDCompositionSurface> background, foreground;
    check(SUCCEEDED(composition->CreateSurface(width, height, DXGI_FORMAT_B8G8R8A8_UNORM,
        DXGI_ALPHA_MODE_PREMULTIPLIED, &background)), "background surface");
    check(SUCCEEDED(composition->CreateSurface(width, height, DXGI_FORMAT_B8G8R8A8_UNORM,
        DXGI_ALPHA_MODE_PREMULTIPLIED, &foreground)), "foreground surface");
    const auto window = CreateWindowExW(WS_EX_NOACTIVATE, L"STATIC", L"Stage transaction test",
        WS_POPUP, -20000, -20000, width, height, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    check(window != nullptr, "single HWND");
    ComPtr<IDCompositionTarget> target; ComPtr<IDCompositionVisual> root, low, high;
    check(SUCCEEDED(composition->CreateTargetForHwnd(window, TRUE, &target))
        && SUCCEEDED(composition->CreateVisual(&root))
        && SUCCEEDED(composition->CreateVisual(&low)) && SUCCEEDED(composition->CreateVisual(&high)), "visuals");
    check(SUCCEEDED(low->SetContent(background.Get())) && SUCCEEDED(high->SetContent(foreground.Get()))
        && SUCCEEDED(root->AddVisual(low.Get(), FALSE, nullptr))
        && SUCCEEDED(root->AddVisual(high.Get(), TRUE, low.Get()))
        && SUCCEEDED(target->SetRoot(root.Get())), "one scene");
    transfer(background.Get(), source, {0, 0, width, height});
    fill(source, {.25F, 0, 0, .5F});
    transfer(foreground.Get(), source, {0, 0, width, height});
    check(SUCCEEDED(composition->Commit()), "commit complete scene");
    for (int frame = 0; frame < 20; ++frame) {
        fill(source, {float(frame % 3) / 3, .2F, .1F, 1});
        transfer(background.Get(), source, {13, 19, 213, 147});
        transfer(foreground.Get(), source, {31, 29, 307, 159});
        check(SUCCEEDED(composition->Commit()), "same-device paired updates");
    }
    ComPtr<IDXGISurface> a, b; POINT offset{};
    check(SUCCEEDED(background->BeginDraw(nullptr, IID_PPV_ARGS(&a), &offset)), "open one update");
    check(FAILED(foreground->BeginDraw(nullptr, IID_PPV_ARGS(&b), &offset)), "two simultaneous updates rejected");
    check(SUCCEEDED(background->EndDraw()), "finish outstanding update");
    // Undefined test-update contents are never committed. Restore the whole scene.
    transfer(background.Get(), source, {0, 0, width, height});
    transfer(foreground.Get(), source, {0, 0, width, height});
    check(SUCCEEDED(composition->Commit()), "recover complete scene after rejected update");
    target->SetRoot(nullptr); composition->Commit(); target.Reset(); DestroyWindow(window);
}
void pixels(const ProjectParseResult& project, ID3D11Device* selected) {
    D3D11TextureSurface reference, actual, foreground;
    check(selected ? reference.resize_on_device(selected, 1280, 720) : reference.resize(1280, 720), "reference");
    check(actual.resize_shared_in_resource_domain(reference, 1280, 720)
        && foreground.resize_shared_in_resource_domain(reference, 1280, 720), "same resource domain");
    LyricRenderer lyrics; SongTitleRenderer title;
    check(lyrics.initialize() && title.initialize(), "existing renderers");
    lyrics.set_font_families(project.config.font_families);
    const auto paint = [&](D3D11TextureSurface& target, double time) {
        check(lyrics.attach_target({RenderTargetKind::direct2d_render_target, target.native_render_target(), 1280, 720})
            && title.attach_native_target(target.native_render_target(), 1280, 720), "unchanged canvas");
        check(title.render(project.config.song_title, time, project.config.engine.fade_duration)
            && lyrics.render_overlay(project.document, time, project.config.engine, project.config.style), "program pixels");
        target.flush_d2d();
    };
    HostHudBlitter blitter;
    UnifiedStageRenderer layered;
    check(layered.configure({StageOutputRole::physical_display,1280,720},3,
        reference.native_d3d_device()), "production layered producer");
    auto preview = layered.subscribe();
    auto* device = static_cast<ID3D11Device*>(reference.native_d3d_device());
    ComPtr<ID3D11DeviceContext> context; device->GetImmediateContext(&context);
    std::uint64_t frame_id{};
    int maximum_error{};
    NativeStagePreviewCompositor preview_compositor;
    for (const auto time : {1.0, 5.0, 15.0, 119.92, 127.13, 134.68}) {
        fill(reference, {.12F, .18F, .24F, 1}); paint(reference, time);
        fill(foreground, {0, 0, 0, 0}); paint(foreground, time);
        fill(actual, {.12F, .18F, .24F, 1});
        check(blitter.draw(actual.native_render_target(),
            {foreground.native_texture(), 0, 0, 1280, 720, UINT64(time * 1000) + 1, true}), "compose retained program");
        actual.flush_d2d();
        const auto expected = reference.read_rgba8(), observed = actual.read_rgba8();
        for (std::size_t i = 0; i < expected.size(); ++i) {
            const auto error = std::abs(int(expected[i]) - int(observed[i]));
            maximum_error = std::max(maximum_error, error);
            check(error <= 1, "transparent program preserves direct pixels (one LSB tolerance)");
        }
        check(layered.render({.timing={1,++frame_id,std::int64_t(time*10000000),166667},
            .project_time=time,.lyrics=&project.document,.config=&project.config,
            .idle_color={.12F,.18F,.24F,1},.separate_program=true})
                == UnifiedStageRenderResult::published, "layered producer real fixture");
        const auto clean=preview.take_latest();
        check(bool(clean), "layered producer preview");
        const auto produced=read_region(device,context.Get(),
            static_cast<ID3D11Texture2D*>(clean->native_resource),{0,0},1280,720,0);
        std::vector<std::uint8_t> baseline(expected.size());
        check(reference.read_bgra8_into(baseline.data()), "direct production baseline");
        for (std::size_t i=0;i<baseline.size();++i)
            check(std::abs(int(baseline[i])-int(produced[i]))<=1,
                "production scene and clean preview preserve real layout and ink");
        const auto composed=preview_compositor.compose(layered.program_frame(),actual.native_texture());
        if(!composed) std::cerr<<"preview compositor HRESULT=0x"<<std::hex
            <<UINT(preview_compositor.last_error())<<std::dec<<'\n';
        check(composed,"compose directly into preview publication target");
        std::vector<std::uint8_t> direct_preview(baseline.size());
        check(actual.read_bgra8_into(direct_preview.data()),"direct preview readback");
        for(std::size_t i=0;i<baseline.size();++i)
            check(std::abs(int(baseline[i])-int(direct_preview[i]))<=1,
                "direct publication keeps layout, ink and alpha");
    }
    check(preview_compositor.compositions()==6,"one direct preview composition per accepted demand");
    check(!preview_compositor.compose({},actual.native_texture()),"invalid scene is rejected");
    std::cout << "transparent_program_max_channel_error=" << maximum_error << '\n';
}
}
int main() {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    try {
        const auto device = layer_test_device();
        submission(device.Get());
        const auto project = layer_test_env(L"KIRAKARA_LAYER_TEST_KRL").empty()
            ? parse_project_text("[00:00.00]alpha beta gamma\n[00:10.00]second line\n[00:20.00]third line")
            : layer_test_project();
        pixels(project, device.Get());
    } catch (const std::exception& error) { std::cerr << "FAIL: " << error.what() << '\n'; return 1; }
    CoUninitialize();
    std::cout << "Native layer submission: offsets, paired surface updates and pixel baseline passed.\n";
}
