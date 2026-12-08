#include "support/legacy_native_hud_program_layers.h"
#include "../apps/show_host/overlay/host_hud_blitter.h"
#include "kirakara/show/lrc_parser.hpp"
#include "kirakara/show/win32/lyric_renderer.hpp"
#include "kirakara/show/win32/song_title_renderer.hpp"
#include "overlay_test_fixture.h"
#include "hud_test_image.h"
#include "../apps/show_host/overlay/host_announcement_renderer.h"
#include <windows.h>
#include <d3d11.h>
#include <cstdlib>
#include <iostream>

using namespace kirakara::show;
using namespace kirakara::show::win32;
namespace {
void expect(bool condition,const char* message) {
    if(condition) return;
    std::cerr<<"FAIL: "<<message<<'\n';std::exit(1);
}
void fill(D3D11TextureSurface& surface,Color color) {
    surface.begin_draw();surface.clear(color);expect(surface.end_draw(),"fill");surface.flush_d2d();
}
void copy(void* device,void* destination,void* source) {
    ID3D11DeviceContext* context{};
    static_cast<ID3D11Device*>(device)->GetImmediateContext(&context);
    context->CopyResource(static_cast<ID3D11Texture2D*>(destination),static_cast<ID3D11Texture2D*>(source));
    context->Release();
}
void save_png(const std::filesystem::path& path,D3D11TextureSurface& surface) {
    using Microsoft::WRL::ComPtr;
    std::filesystem::create_directories(path.parent_path());
    std::vector<BYTE> pixels(std::size_t(surface.width())*surface.height()*4);
    expect(surface.read_bgra8_into(pixels.data()),"snapshot pixels");
    ComPtr<IWICImagingFactory> factory;ComPtr<IWICStream> stream;
    ComPtr<IWICBitmapEncoder> encoder;ComPtr<IWICBitmapFrameEncode> frame;
    auto format=GUID_WICPixelFormat32bppBGRA;
    expect(SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory,nullptr,CLSCTX_INPROC_SERVER,IID_PPV_ARGS(&factory)))
        &&SUCCEEDED(factory->CreateStream(&stream))&&SUCCEEDED(stream->InitializeFromFilename(path.c_str(),GENERIC_WRITE))
        &&SUCCEEDED(factory->CreateEncoder(GUID_ContainerFormatPng,nullptr,&encoder))
        &&SUCCEEDED(encoder->Initialize(stream.Get(),WICBitmapEncoderNoCache))
        &&SUCCEEDED(encoder->CreateNewFrame(&frame,nullptr))&&SUCCEEDED(frame->Initialize(nullptr))
        &&SUCCEEDED(frame->SetSize(surface.width(),surface.height()))&&SUCCEEDED(frame->SetPixelFormat(&format))
        &&SUCCEEDED(frame->WritePixels(surface.height(),surface.width()*4,UINT(pixels.size()),pixels.data()))
        &&SUCCEEDED(frame->Commit())&&SUCCEEDED(encoder->Commit()),"snapshot PNG");
}
void run_external() {
    const auto project=layer_test_project();
    const auto selected=layer_test_device();
    for(const auto width:{1280U,1920U}) {
        const auto height=width*9/16;
        UnifiedStageRenderer renderer;
        expect(renderer.configure({StageOutputRole::physical_display,width,height},3,selected.Get()),"external renderer");
        auto preview=renderer.subscribe();auto* device=renderer.native_d3d_device();
        D3D11TextureSurface video,reference,actual,unlayered;
        for(auto* surface:{&video,&reference,&actual,&unlayered})
            expect(surface->resize_on_device(device,width,height),"external canvas");
        fill(video,{.12F,.18F,.24F,1});
        LyricRenderer lyrics;SongTitleRenderer title;
        expect(lyrics.initialize()&&title.initialize(),"external reference renderers");
        lyrics.set_font_families(project.config.font_families);
        HostHudState state;state.options={true,true,true};state.network_name=L"测试网络";state.network_wifi=true;
        state.current={L"多行歌词示例",L"演唱者"};state.queue.resize(4,{L"待播歌曲",L"演唱者"});
        const auto qr=make_hud_test_image();HostHudRenderer card_renderer;
        HostHudActionRenderer actions;HostAnnouncementRenderer ticker;
        HostAnnouncementText text{1,true,L"欢迎使用 Kirakara！　·　当前播放：多行歌词示例　·　下一首：待播歌曲"};
        LegacyNativeHudProgramLayers regions;HostHudBlitter strip,card,action;
        std::size_t affected_pixels{},saved{};
        for(std::size_t i=0;i<project.document.lines.size();i+=std::max<std::size_t>(1,project.document.lines.size()/16)) {
            const auto time=project.document.lines[i].start_time+.1;
            const auto request=UnifiedStageRenderRequest{.timing={1,i,std::int64_t(time*10000000),166667},
                .project_time=time,.video_texture=video.native_texture(),.video_width=width,.video_height=height,
                .video_identity={true,1,0,width,height},.lyrics=&project.document,.config=&project.config,.record_program=true};
            expect(renderer.render(request)==UnifiedStageRenderResult::published,"external program frame");
            auto frame=preview.take_latest();expect(bool(frame),"external clean frame");
            HostHudLayers raw;
            raw.card=card_renderer.render(device,width,height,&state,qr,true,{false,1,1,time,false});
            raw.action=actions.render(device,width,height,raw.card,{HostHudAction::pause,1});
            raw.announcement=ticker.render(device,width,height,&text,true,raw.card,100+time);
            auto layered=raw;
            expect(regions.apply(renderer.program_drawing(),layered),"external regional layering");
            copy(device,actual.native_texture(),frame->native_resource);
            expect(strip.draw(actual.native_render_target(),layered.announcement)
                &&card.draw(actual.native_render_target(),layered.card)
                &&action.draw(actual.native_render_target(),layered.action),"external physical stack");
            actual.flush_d2d();const auto result=actual.read_rgba8();
            copy(device,unlayered.native_texture(),frame->native_resource);
            expect(strip.draw(unlayered.native_render_target(),raw.announcement)
                &&card.draw(unlayered.native_render_target(),raw.card)
                &&action.draw(unlayered.native_render_target(),raw.action),"old topmost reference");
            unlayered.flush_d2d();const auto old=unlayered.read_rgba8();
            copy(device,reference.native_texture(),video.native_texture());
            expect(strip.draw(reference.native_render_target(),raw.announcement)
                &&card.draw(reference.native_render_target(),raw.card)
                &&title.attach_native_target(reference.native_render_target())
                &&title.render(project.config.song_title,time,project.config.engine.fade_duration)
                &&lyrics.attach_native_target(reference.native_render_target())
                &&lyrics.render_overlay(project.document,time,project.config.engine,project.config.style)
                &&action.draw(reference.native_render_target(),raw.action),"external fresh reference");
            reference.flush_d2d();const auto expected=reference.read_rgba8();
            std::size_t errors{},occlusion{};
            for(std::size_t p=0;p<result.size();++p) {
                errors+=std::abs(int(expected[p])-int(result[p]))>1;
                occlusion+=std::abs(int(old[p])-int(result[p]))>8;
            }
            expect(errors==0,"external KRL native layers equal fresh ordered drawing");
            affected_pixels+=occlusion;
            std::cout<<"external width="<<width<<" time="<<time<<" affected="<<occlusion
                <<" patches="<<regions.compositions()<<'\n';
            const auto output=layer_test_env(L"KIRAKARA_LAYER_SNAPSHOTS");
            if(width==1920 && occlusion && !output.empty() && saved<2) {
                const auto root=std::filesystem::path(output);
                save_png(root/("audience-"+std::to_string(saved)+".png"),actual);
                save_png(root/("old-topmost-"+std::to_string(saved)+".png"),unlayered);
                ++saved;
            }
        }
        expect(affected_pixels>0,"external fixture really overlaps audience UI");
        std::cout<<"external KRL verified at "<<width<<"x"<<height<<", affected components="<<affected_pixels<<'\n';
    }
}
void run() {
    UnifiedStageRenderer renderer;
    expect(renderer.configure({StageOutputRole::physical_display,640,360}),"renderer");
    auto preview=renderer.subscribe();
    auto config=default_app_config();
    config.engine.indicator.enabled=false;
    config.engine.fade_mode=FadeMode::disabled;
    config.style.show_role_labels=true;
    for(const auto* role:{"A","B"}) {
        auto& profile=config.style.character_profiles[role];
        profile.image_mode=false;profile.display_name=role;profile.label_scale=45;
    }
    config.song_title.enabled=true;config.song_title.duration=15;config.song_title.text_fade=false;
    SongTitleBlock title;title.lines={"TITLE"};title.style.x=900;title.style.y=100;
    config.song_title.blocks={title};
    const auto document=parse_lrc("【>LRLR】\n[00:10:00]{A|a>aa}[00:11:00]\n"
        "【@A+B】[00:10:00]{B|b>bb}[00:11:00]\n[00:10:00]{C|c>cc}[00:11:00]\n"
        "[00:10:00]{D|d>dd}[00:11:00]\n【>LR】\n"
        "[00:30:00]{E|e>ee}[00:31:00]\n[00:30:00]{F|f>ff}[00:31:00]",config.engine).document;
    auto* device=renderer.native_d3d_device();
    D3D11TextureSurface video,reference,actual,red,blue,green;
    for(auto* surface:{&video,&reference,&actual}) expect(surface->resize_on_device(device,640,360),"canvas");
    for(auto* surface:{&red,&blue,&green}) expect(surface->resize_on_device(device,16,16),"tile");
    fill(video,{.15F,.25F,.35F,1});fill(red,{1,0,0,1});fill(blue,{0,0,1,1});fill(green,{0,1,0,1});
    HostHudBlitter strip,card,action;
    LyricRenderer lyric;SongTitleRenderer titles;
    expect(lyric.initialize()&&titles.initialize(),"reference renderers");
    lyric.set_font_families(config.font_families);
    HostHudLayers raw;
    raw.announcement={blue.native_texture(),0,0,640,90,1,true,.5F};
    raw.card={red.native_texture(),240,10,390,300,1,true,.7F};
    raw.action={green.native_texture(),280,80,190,130,1,true,.8F};
    LegacyNativeHudProgramLayers regions;
    StageFrameLease frame;
    Seconds time=10.5;
    std::vector<std::uint8_t> clean;
    for(int step=0;step<12;++step) {
        const bool fresh=step==0||step==8||step==10;
        if(step==1) raw.card.opacity=.3F;
        if(step==2) {raw.card.height=220;raw.action.y=230;}
        if(step==3) {raw.card.height=300;raw.action.y=80;}
        if(step==4) raw.card.visible=false;
        if(step==5) {raw.card.visible=true;raw.card.x=20;}
        if(step==6) raw.announcement.visible=false;
        if(step==7) {raw.announcement.visible=true;raw.announcement.width=380;}
        if(step==8) time=30.5;
        if(step==9) {raw.card.width=290;raw.card.height=160;}
        if(step==10) time=70;
        if(step==11) raw={};
        if(fresh) {
            frame={};
            expect(renderer.render({.timing={1,std::uint64_t(step),step*166667LL,166667},.project_time=time,
                .video_texture=video.native_texture(),.video_width=640,.video_height=360,
                .video_identity={true,1,0,640,360},.lyrics=&document,.config=&config,.record_program=true})
                ==UnifiedStageRenderResult::published,"record clean shared program");
            frame=preview.take_latest();
            expect(bool(frame),"preview receives clean frame");
            copy(device,actual.native_texture(),frame->native_resource);clean=actual.read_rgba8();
        }
        const auto snapshot=renderer.program_drawing();
        expect(snapshot.valid()&&snapshot.timing.frame_id==frame->timing.frame_id,"paired background and foreground");
        auto composed=raw;
        expect(regions.apply(snapshot,composed),"regional audience layers");
        const auto count=regions.compositions();
        auto repeated=raw;
        expect(regions.apply(snapshot,repeated)&&regions.compositions()==count,"cached regional layers");
        copy(device,actual.native_texture(),frame->native_resource);
        expect(strip.draw(actual.native_render_target(),composed.announcement)
            &&card.draw(actual.native_render_target(),composed.card)
            &&action.draw(actual.native_render_target(),composed.action),"compose physical-output layers");
        actual.flush_d2d();const auto pixels=actual.read_rgba8();
        copy(device,reference.native_texture(),video.native_texture());
        expect(strip.draw(reference.native_render_target(),raw.announcement)
            &&card.draw(reference.native_render_target(),raw.card),"reference low layers");
        expect(titles.attach_native_target(reference.native_render_target())
            &&titles.render(config.song_title,time,config.engine.fade_duration)
            &&lyric.attach_native_target(reference.native_render_target())
            &&lyric.render_overlay(document,time,config.engine,config.style)
            &&action.draw(reference.native_render_target(),raw.action),"reference foreground and action");
        reference.flush_d2d();
        const auto expected=reference.read_rgba8();
        std::size_t bad{};int maximum{};
        for(std::size_t i=0;i<pixels.size();++i) {
            const auto delta=std::abs(int(pixels[i])-int(expected[i]));bad+=delta>1;maximum=std::max(maximum,delta);
        }
        std::cout<<"step="<<step<<" patches="<<count<<" mismatch="<<bad<<" maximum="<<maximum<<'\n';
        expect(bad==0,"physical regional stack matches low UI / title / all lyric tracks / top action");
        copy(device,actual.native_texture(),frame->native_resource);
        expect(actual.read_rgba8()==clean,"audience updates never mutate preview pixels");
        expect(!preview.take_latest(),"paused HUD updates never publish preview frames");
    }
    expect(renderer.rendered_frames()==3,"only program changes render clean frames");
    renderer.clear_program_drawing();regions.reset();
    expect(!renderer.program_drawing().valid(),"disable releases optional drawing");
    frame={};
    expect(renderer.render({.timing={2,0,0,166667},.draw_song_title=false,.draw_lyrics=false,.record_program=true})
        ==UnifiedStageRenderResult::published,"empty idle recording");
    auto idle=renderer.program_drawing();
    expect(idle.valid()&&!idle.foreground->intersects(0,0,640,360),"empty program has no occlusion");
    renderer.retire();
    expect(!renderer.program_drawing().valid(),"retire invalidates borrowed drawing");
}
}
int main() {
    expect(SUCCEEDED(CoInitializeEx(nullptr,COINIT_MULTITHREADED)),"COM");
    if(!layer_test_env(L"KIRAKARA_LAYER_TEST_KRL").empty()) run_external();else run();
    CoUninitialize();std::cout<<"audience program-layer tests passed\n";
}
