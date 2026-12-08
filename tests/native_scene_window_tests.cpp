#include "overlay_test_fixture.h"
#include "../apps/show_host/overlay/host_hud_blitter.h"
#include "../apps/show_host/overlay/host_hud_renderer.h"
#include "../apps/show_host/overlay/physical_hud_output.h"
#include "kirakara/show/win32/d3d11_texture_surface.hpp"
#include "kirakara/show/win32/stage_window_presenter.hpp"

#include <dwmapi.h>
#include <algorithm>
#include <array>
#include <cmath>

using namespace kirakara::show;
using namespace kirakara::show::win32;
using Microsoft::WRL::ComPtr;

namespace {
constexpr UINT width=384, height=216;
void check(bool value,const char* message) { if(!value) throw std::runtime_error(message); }
struct Resource final : StageFrameResource {
    ComPtr<ID3D11Texture2D> texture;
    explicit Resource(void* input):texture(static_cast<ID3D11Texture2D*>(input)) {}
    void* native_resource() noexcept override { return texture.Get(); }
    std::uintptr_t shared_handle() const noexcept override { return 0; }
};
StageFrameLease lease(D3D11TextureSurface& surface,StageFrameTiming timing) {
    StageFramePool pool;
    check(pool.configure({StageOutputRole::physical_display,surface.width(),surface.height()},
        [&](const auto&,std::size_t){return std::make_shared<Resource>(surface.native_texture());},1),"lease pool");
    return pool.try_acquire().publish(timing);
}
void fill(D3D11TextureSurface& surface,Color color) {
    surface.begin_draw();surface.clear(color);check(surface.end_draw(),"fill");surface.flush_d2d();
}
std::vector<std::uint8_t> read(D3D11TextureSurface& surface) {
    std::vector<std::uint8_t> pixels(std::size_t(surface.width())*surface.height()*4);
    check(surface.read_bgra8_into(pixels.data()),"reference pixels");return pixels;
}
std::vector<std::uint8_t> screen(HWND window) {
    // Test-only desktop capture. The producer has no Map/Flush after upload.
    MSG message{};while(PeekMessageW(&message,window,0,0,PM_REMOVE)) DispatchMessageW(&message);
    check(SUCCEEDED(DwmFlush()),"DWM flush for capture");Sleep(35);
    RECT rect{};GetClientRect(window,&rect);POINT origin{};ClientToScreen(window,&origin);
    const auto w=rect.right,h=rect.bottom;
    HDC desktop=GetDC(nullptr),memory=CreateCompatibleDC(desktop);
    BITMAPINFO info{};info.bmiHeader.biSize=sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth=w;info.bmiHeader.biHeight=-h;
    info.bmiHeader.biPlanes=1;info.bmiHeader.biBitCount=32;info.bmiHeader.biCompression=BI_RGB;
    void* data{};const auto bitmap=CreateDIBSection(desktop,&info,DIB_RGB_COLORS,&data,nullptr,0);
    check(bitmap && data,"capture bitmap");const auto previous=SelectObject(memory,bitmap);
    check(BitBlt(memory,0,0,w,h,desktop,origin.x,origin.y,SRCCOPY|CAPTUREBLT),"capture own window");
    GdiFlush();std::vector<std::uint8_t> pixels(static_cast<std::uint8_t*>(data),
        static_cast<std::uint8_t*>(data)+std::size_t(w)*h*4);
    SelectObject(memory,previous);DeleteObject(bitmap);DeleteDC(memory);ReleaseDC(nullptr,desktop);
    return pixels;
}
int compare(const std::vector<std::uint8_t>& a,const std::vector<std::uint8_t>& b) {
    check(a.size()==b.size(),"same capture dimensions");int maximum{};std::uint64_t total{};
    for(std::size_t i=0;i<a.size();++i) if(i%4!=3) {
        const auto delta=std::abs(int(a[i])-int(b[i]));maximum=std::max(maximum,delta);total+=delta;
    }
    std::cout<<" max="<<maximum<<" mean="<<double(total)/(a.size()/4*3)<<'\n';
    return maximum;
}
void scaled_samples(const std::vector<std::uint8_t>& expected,const std::vector<std::uint8_t>& actual,
        UINT w,UINT h) {
    for(const POINT point:std::array<POINT,8>{{{10,10},{65,25},{90,45},{130,65},
            {175,95},{240,130},{300,180},{370,205}}}) {
        const auto before=(std::size_t(point.y)*width+point.x)*4;
        const auto after=(std::size_t(UINT((point.y+.5F)*h/height))*w+UINT((point.x+.5F)*w/width))*4;
        for(int c=0;c<3;++c) check(std::abs(int(expected[before+c])-int(actual[after+c]))<=2,
            "all five layers share the resize transform");
    }
}
}

int main() {
    HWND window{};
    const auto set_dpi=reinterpret_cast<DPI_AWARENESS_CONTEXT (WINAPI*)(DPI_AWARENESS_CONTEXT)>(
        GetProcAddress(GetModuleHandleW(L"user32.dll"),"SetThreadDpiAwarenessContext"));
    const auto previous=set_dpi?set_dpi(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2):nullptr;
    try {
        check(SUCCEEDED(CoInitializeEx(nullptr,COINIT_MULTITHREADED)),"COM");
        const auto selected=layer_test_device();
        D3D11TextureSurface reference;
        check(selected ? reference.resize_on_device(selected.Get(),width,height)
            : reference.resize(width,height),"reference surface");
        auto* device=reference.native_d3d_device();
        RECT work{};SystemParametersInfoW(SPI_GETWORKAREA,0,&work,0);
        window=CreateWindowExW(WS_EX_NOACTIVATE|WS_EX_TOPMOST,L"STATIC",L"Kirakara scene pixel test",
            WS_POPUP,work.left+40,work.top+40,width,height,nullptr,nullptr,GetModuleHandleW(nullptr),nullptr);
        check(window,"test HWND");ShowWindow(window,SW_SHOWNOACTIVATE);
        StageWindowPresenter flat;check(flat.initialize(window,device),"reference presenter");
        PhysicalHudOutput output;HostHudBlitter blitter;
        for(int frame=0;frame<12;++frame) {
            D3D11TextureSurface background,foreground,ticker,card,action;
            for(auto* surface:{&background,&foreground})
                check(surface->resize_on_device(device,width,height),"program textures");
            for(auto* surface:{&ticker,&card,&action})
                check(surface->resize_on_device(device,120,60),"HUD textures");
            fill(background,{float(frame%3)/4,.2F,.35F,1});
            fill(foreground,{0,0,0,0});
            check(foreground.clear_rect(80,35,200,120,{.7F,.8F,.9F,.75F}),"program marker");foreground.flush_d2d();
            fill(ticker,{.1F,.8F,.1F,.8F});fill(card,{.1F,.1F,.9F,.8F});fill(action,{.9F,.1F,.1F,.8F});
            const StageFrameTiming timing{std::uint64_t(1+frame/4),std::uint64_t(frame%4),frame*166667,166667};
            UnifiedStageProgramFrame program{lease(background,timing),lease(foreground,timing),timing};
            HostHudLayers hud;
            hud.announcement={ticker.native_texture(),50,20,120,60,std::uint64_t(frame),frame%4!=1};
            hud.card={card.native_texture(),100+UINT(frame%2)*10,50,120,60,std::uint64_t(frame),frame%4!=2};
            hud.action={action.native_texture(),150,80,120,60,std::uint64_t(frame),frame%4!=3};
            hud.card.opacity=frame%3==1?.5F:1;
            const auto draw=[&](D3D11TextureSurface& source,UINT x,UINT y,float opacity=1) {
                HostHudFrame frame{source.native_texture(),x,y,source.width(),source.height(),1,true};
                frame.opacity=opacity;
                check(blitter.draw(reference.native_render_target(),frame),"reference layer");
            };
            fill(reference,{0,0,0,1});draw(background,0,0);
            if(hud.announcement.visible)draw(ticker,hud.announcement.x,hud.announcement.y);
            if(hud.card.visible)draw(card,hud.card.x,hud.card.y,hud.card.opacity);
            draw(foreground,0,0);
            if(hud.action.visible)draw(action,hud.action.x,hud.action.y);
            reference.flush_d2d();
            // All reference Map calls occur before the DComp uploads below.
            const auto expected=read(reference);
            if(frame==0) {
                check(flat.present(lease(reference,timing),false),"reference flat present");
                std::cout<<"flat capture";check(compare(expected,screen(window))<=2,"flat screen reference");
                check(output.initialize(window,device),"single DComp scene");
            }
            check(output.present_program(program,hud),"scene transaction");
            std::cout<<"scene "<<frame;check(compare(expected,screen(window))<=2,"actual scene pixels and order");
            const auto uploads=output.submissions();
            check(output.present_program(program,hud)&&output.submissions()==uploads,"static reuse");
            const auto program_uploads=output.program_submissions();
            auto moving=hud;moving.action.x+=3;
            check(output.present(moving) && output.program_submissions()==program_uploads,
                "HUD-only movement never recopies program planes");
            check(output.present(hud),"restore HUD position");
            if(frame==5) {
                check(output.recover_output(),"recover complete accepted scene");
                std::cout<<"recovered";check(compare(expected,screen(window))<=2,"recovered pixels");
            }
            if(frame==7) {
                D3D11TextureSurface wrong_device,new_background,new_card;
                check(wrong_device.resize(width,height)
                    && new_background.resize_on_device(device,width,height)
                    && new_card.resize_on_device(device,120,60),"failed-update fixtures");
                fill(wrong_device,{1,0,0,1});fill(new_background,{1,0,0,1});
                fill(new_card,{1,0,0,1});
                auto invalid=program;invalid.timing.frame_id+=100;
                invalid.background=lease(new_background,invalid.timing);
                invalid.foreground=lease(wrong_device,invalid.timing);
                auto wrong_hud=hud;wrong_hud.card.visible=true;
                wrong_hud.card.texture=new_card.native_texture();++wrong_hud.card.revision;
                check(!output.present_program(invalid,wrong_hud),"reject foreign foreground after earlier surface writes");
                card=D3D11TextureSurface{};
                check(output.last_timing().frame_id==program.timing.frame_id,"failed scene keeps accepted identity");
                std::cout<<"uncommitted failure";check(compare(expected,screen(window))<=2,"partial scene never reaches screen");
                check(output.present(hud),"restore every accepted surface before another HUD commit");
                std::cout<<"repaired";check(compare(expected,screen(window))<=2,"accepted scene survives failed update");
            }
            if(frame==9) {
                for(const SIZE size:std::array<SIZE,4>{{{576,324},{320,180},{512,288},{384,216}}}) {
                    check(SetWindowPos(window,nullptr,0,0,size.cx,size.cy,SWP_NOMOVE|SWP_NOACTIVATE|SWP_NOZORDER),"resize HWND");
                    check(output.resize(size.cx,size.cy)&&output.present(hud),"commit unified scene transform");
                    scaled_samples(expected,screen(window),size.cx,size.cy);
                }
            }
        }
        output.shutdown();flat.shutdown();DestroyWindow(window);window=nullptr;
        CoUninitialize();if(previous)set_dpi(previous);
        std::cout<<"Visible native scene: five-layer order, epochs, fades and recovery passed.\n";
        return 0;
    } catch(const std::exception& e) {
        if(window)DestroyWindow(window);if(previous)set_dpi(previous);
        std::cerr<<"FAIL: "<<e.what()<<'\n';return 1;
    }
}
