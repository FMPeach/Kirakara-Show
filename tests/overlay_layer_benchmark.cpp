#include "overlay_test_fixture.h"
#include "hud_test_image.h"
#include "../apps/show_host/overlay/host_announcement_renderer.h"
#include "support/legacy_native_hud_program_layers.h"
#include "../apps/show_host/overlay/host_hud_blitter.h"
#include "../apps/show_host/overlay/physical_hud_output.h"
#include "../apps/show_host/stage/native_stage_preview_compositor.h"
#include "kirakara/show/win32/stage_window_presenter.hpp"
#include <psapi.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <numeric>
#include <thread>

using namespace kirakara::show;
using namespace kirakara::show::win32;
using Microsoft::WRL::ComPtr;
using Clock=std::chrono::steady_clock;
namespace {
void check(bool value,const char* message) { if(!value) throw std::runtime_error(message); }
double number(const wchar_t* name,double fallback) {
    const auto value=layer_test_env(name);return value.empty()?fallback:std::stod(value);
}
struct Usage {
    SIZE_T bytes{};DWORD handles{};
    std::uint64_t cpu_ticks{};
    Usage() {
        PROCESS_MEMORY_COUNTERS_EX memory{};memory.cb=sizeof(memory);
        GetProcessMemoryInfo(GetCurrentProcess(),reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&memory),sizeof(memory));
        bytes=memory.PrivateUsage;GetProcessHandleCount(GetCurrentProcess(),&handles);
        FILETIME created{},exited{},kernel{},user{};
        if(GetProcessTimes(GetCurrentProcess(),&created,&exited,&kernel,&user))
            cpu_ticks=(std::uint64_t(kernel.dwHighDateTime)<<32|kernel.dwLowDateTime)
                +(std::uint64_t(user.dwHighDateTime)<<32|user.dwLowDateTime);
    }
};
struct GpuTimer {
    // Timestamp interval on this device, including submission gaps. It is not
    // an engine-utilization or board-power measurement. Flush/waits stay here.
    ComPtr<ID3D11DeviceContext> context;
    ComPtr<ID3D11Query> disjoint,start,finish;
    bool pending{},measured{};
    explicit GpuTimer(ID3D11Device* device) {
        device->GetImmediateContext(&context);
        D3D11_QUERY_DESC query{D3D11_QUERY_TIMESTAMP_DISJOINT,0};
        check(SUCCEEDED(device->CreateQuery(&query,&disjoint)),"disjoint query");
        query.Query=D3D11_QUERY_TIMESTAMP;
        check(SUCCEEDED(device->CreateQuery(&query,&start))&&SUCCEEDED(device->CreateQuery(&query,&finish)),"timestamps");
    }
    void begin() {context->Begin(disjoint.Get());context->End(start.Get());}
    void read(ID3D11Query* query,void* data,UINT size) {
        const auto deadline=Clock::now()+std::chrono::seconds(3);
        HRESULT result{};
        do {
            result=context->GetData(query,data,size,D3D11_ASYNC_GETDATA_DONOTFLUSH);
            if(result!=S_FALSE) break;
            check(Clock::now()<deadline,"GPU query timeout");Sleep(1);
        } while(true);
        check(result==S_OK,"GPU query read failed");
    }
    void end(bool sample) {
        context->End(finish.Get());context->End(disjoint.Get());
        pending=true;measured=sample;
    }
    bool collect(double& elapsed,bool drain=false) {
        if(!pending) return false;
        D3D11_QUERY_DATA_TIMESTAMP_DISJOINT data{};
        UINT64 a{},b{};
        if(drain) {
            context->Flush();read(disjoint.Get(),&data,sizeof(data));
            read(start.Get(),&a,sizeof(a));read(finish.Get(),&b,sizeof(b));
        } else if(context->GetData(disjoint.Get(),&data,sizeof(data),D3D11_ASYNC_GETDATA_DONOTFLUSH)!=S_OK
            || context->GetData(start.Get(),&a,sizeof(a),D3D11_ASYNC_GETDATA_DONOTFLUSH)!=S_OK
            || context->GetData(finish.Get(),&b,sizeof(b),D3D11_ASYNC_GETDATA_DONOTFLUSH)!=S_OK) return false;
        pending=false;
        elapsed=data.Disjoint || !data.Frequency || b<a ? -1.0 : double(b-a)*1000.0/double(data.Frequency);
        return true;
    }
};
double percentile(std::vector<double> values,double fraction) {
    if(values.empty()) return -1;
    std::sort(values.begin(),values.end());return values[std::min(values.size()-1,std::size_t(values.size()*fraction))];
}
class Pacer {
    HANDLE timer_{CreateWaitableTimerExW(nullptr,nullptr,2,TIMER_ALL_ACCESS)};
public:
    Pacer() { if(!timer_) timer_=CreateWaitableTimerW(nullptr,FALSE,nullptr); }
    ~Pacer() { if(timer_) CloseHandle(timer_); }
    void wait(Clock::time_point deadline) {
        if(deadline<=Clock::now()) return;
        LARGE_INTEGER due{};
        due.QuadPart=-std::max<std::int64_t>(1,std::chrono::duration_cast<
            std::chrono::duration<std::int64_t,std::ratio<1,10000000>>>(deadline-Clock::now()).count());
        if(timer_ && SetWaitableTimer(timer_,&due,0,nullptr,nullptr,FALSE)) WaitForSingleObject(timer_,INFINITE);
        else std::this_thread::sleep_until(deadline);
    }
};
void run(const ProjectParseResult& project,ID3D11Device* selected,int round,bool layered,bool paused) {
    const auto seconds=number(L"KIRAKARA_LAYER_BENCH_SECONDS",60);
    const auto warm=number(L"KIRAKARA_LAYER_BENCH_WARM",15);
    const auto anchor=number(L"KIRAKARA_LAYER_TEST_TIME",119.92);
    const auto mode=layer_test_env(L"KIRAKARA_LAYER_BENCH_OUTPUT");
    const bool physical=mode!=L"preview",want_preview=mode!=L"physical";
    const bool hud_enabled=number(L"KIRAKARA_LAYER_BENCH_HUD",1)!=0 && physical;
    const bool scene=physical && layered;
    UnifiedStageRenderer renderer;
    check(renderer.configure({StageOutputRole::physical_display,1920,1080},3,selected),"renderer");
    auto preview=renderer.subscribe();auto* device=static_cast<ID3D11Device*>(renderer.native_d3d_device());
    D3D11TextureSurface video,output;
    check(video.resize_on_device(device,1920,1080),"video source");
    if(want_preview) check(output.resize_on_device(device,1920,1080),"preview target");
    video.begin_draw();video.clear({.12F,.18F,.24F,1});check(video.end_draw(),"background");video.flush_d2d();
    HostHudState state;state.options={true,true,true};state.network_name=L"测试网络";state.network_wifi=true;
    state.current={L"多行歌词示例",L"演唱者"};state.queue.resize(4,{L"待播歌曲",L"演唱者"});
    const auto qr=make_hud_test_image();HostHudRenderer cards;HostHudActionRenderer actions;
    HostAnnouncementRenderer ticker;HostAnnouncementText text{1,true,L"欢迎使用 Kirakara！　·　当前播放：多行歌词　·　下一首：待播歌曲"};
    LegacyNativeHudProgramLayers regions;
    NativeStagePreviewCompositor preview_compositor;
    const auto window=physical ? CreateWindowExW(WS_EX_NOACTIVATE,L"STATIC",L"Native benchmark",
        WS_POPUP,-20000,-20000,1920,1080,nullptr,nullptr,GetModuleHandleW(nullptr),nullptr):nullptr;
    StageWindowPresenter flat_presenter;PhysicalHudOutput audience;
    if(physical) {
        check(window && audience.initialize(window,device),"physical target");
        if(!scene) check(flat_presenter.initialize(window,device),"legacy flat presenter");
        ShowWindow(window,SW_SHOWNOACTIVATE);
    }
    std::array<std::unique_ptr<GpuTimer>,8> timers;
    for(auto& timer:timers) timer=std::make_unique<GpuTimer>(device);
    ComPtr<ID3D11DeviceContext> copy;device->GetImmediateContext(&copy);
    StageFrameLease frame;std::uint64_t index{};
    std::vector<double> cpu,gpu;cpu.reserve(std::size_t(seconds*61));gpu.reserve(cpu.capacity());
    Usage before;std::uint64_t start_compositions{},start_frames{},card_rasters{},start_uploads{},start_previews{};
    const auto start=Clock::now();const auto sample=start+std::chrono::duration<double>(warm);
    const auto finish=sample+std::chrono::duration<double>(seconds);
    auto next_tick=start;
    Pacer pacer;
    while(Clock::now()<finish) {
        MSG message{};
        while(PeekMessageW(&message,nullptr,0,0,PM_REMOVE)) {
            TranslateMessage(&message);DispatchMessageW(&message);
        }
        const bool measured=Clock::now()>=sample;
        if(measured && cpu.empty()) {
            before=Usage{};start_compositions=regions.compositions();start_frames=renderer.rendered_frames();
            card_rasters=cards.rasterizations();
            start_uploads=audience.program_submissions();start_previews=preview_compositor.compositions();
        }
        const auto elapsed=std::chrono::duration<double>(Clock::now()-start).count();
        auto& timer=*timers[index%timers.size()];double completed{};
        if(timer.collect(completed) && timer.measured && completed>=0) gpu.push_back(completed);
        const bool sampled=!timer.pending;
        if(sampled) timer.begin();
        const auto began=Clock::now();
        const bool fresh=!paused || !frame;
        if(fresh) {
            const double time=anchor+std::fmod(elapsed,.2);
            check(renderer.render({.timing={1,index,std::int64_t(time*10000000),166667},.project_time=time,
                .video_texture=video.native_texture(),.video_width=1920,.video_height=1080,
                .video_identity={true,1,std::uint64_t(elapsed*30),1920,1080},.lyrics=&project.document,.config=&project.config,
                .record_program=physical && !scene,.separate_program=scene,
                .publish_clean_frame=!scene})==UnifiedStageRenderResult::published,"program render");
            frame=scene ? renderer.program_frame().foreground : preview.take_latest();
            check(bool(frame),"program publication");
        }
        HostHudLayers layers;
        if(hud_enabled) {
            layers.card=cards.render(device,1920,1080,&state,qr,true,{false,1,1,10000+elapsed,false});
            layers.action=actions.render(device,1920,1080,layers.card,{HostHudAction::pause,1});
            layers.announcement=ticker.render(device,1920,1080,&text,true,layers.card,10000+elapsed);
        }
        if(physical) {
            if(scene) check(audience.present_program(renderer.program_frame(),layers),"scene present");
            else {
                check(regions.apply(renderer.program_drawing(),layers),"legacy audience regions");
                if(fresh) check(flat_presenter.present(frame,false),"legacy base present");
                check(audience.present(layers),"legacy regional HUD present");
            }
        }
        if(want_preview && fresh) {
            if(scene) check(preview_compositor.compose(renderer.program_frame(),output.native_texture()),"direct preview");
            else copy->CopyResource(static_cast<ID3D11Texture2D*>(output.native_texture()),
                static_cast<ID3D11Texture2D*>(frame->native_resource));
        }
        const auto ms=std::chrono::duration<double,std::milli>(Clock::now()-began).count();
        if(sampled) timer.end(measured);
        if(measured) cpu.push_back(ms);
        ++index;
        next_tick+=std::chrono::microseconds(16667);
        const auto now=Clock::now();
        if(next_tick<now) next_tick+=std::chrono::microseconds(16667)*((now-next_tick)/std::chrono::microseconds(16667)+1);
        pacer.wait(next_tick);
    }
    const Usage after;
    for(auto& timer:timers) {
        double completed{};
        if(timer->collect(completed,true) && timer->measured && completed>=0) gpu.push_back(completed);
    }
    std::cout<<"round="<<round<<" scene="<<scene<<" output="<<(physical?(want_preview?"both":"physical"):"preview")
        <<" hud="<<hud_enabled<<" paused="<<paused<<" frames="<<cpu.size()
        <<" cpu_mean_ms="<<std::accumulate(cpu.begin(),cpu.end(),0.0)/std::max<std::size_t>(1,cpu.size())
        <<" cpu_p95="<<percentile(cpu,.95)<<" cpu_p99="<<percentile(cpu,.99)
        <<" gpu_mean_ms="<<std::accumulate(gpu.begin(),gpu.end(),0.0)/std::max<std::size_t>(1,gpu.size())
        <<" gpu_p95="<<percentile(gpu,.95)<<" gpu_samples="<<gpu.size()
        <<" clean_frames="<<renderer.rendered_frames()-start_frames
        <<" patches="<<regions.compositions()-start_compositions
        <<" plane_uploads="<<audience.program_submissions()-start_uploads
        <<" preview_compositions="<<preview_compositor.compositions()-start_previews
        <<" card_raster_delta="<<cards.rasterizations()-card_rasters
        <<" private_delta="<<static_cast<long long>(after.bytes)-static_cast<long long>(before.bytes)
        <<" handles_delta="<<static_cast<long long>(after.handles)-before.handles<<'\n'<<std::flush;
    std::cout<<"process_cpu_one_core_percent="<<double(after.cpu_ticks-before.cpu_ticks)/100000.0/seconds<<'\n'<<std::flush;
    check(!paused || renderer.rendered_frames()==1,"paused overlay must not drive clean frames");
    check(cards.rasterizations()==(hud_enabled?1:0),"static QR remains cached");
    check(!scene || regions.compositions()==0,"new scene never repaints program regions");
    audience.shutdown();flat_presenter.shutdown();if(window) DestroyWindow(window);
}
}
int main() {
    CoInitializeEx(nullptr,COINIT_MULTITHREADED);
    try {
        const auto project=layer_test_project();const auto device=layer_test_device();
        const int rounds=int(number(L"KIRAKARA_LAYER_BENCH_ROUNDS",3));
        const bool paused=number(L"KIRAKARA_LAYER_BENCH_PAUSED",0)!=0;
        for(int i=0;i<rounds;++i) {
            run(project,device.Get(),i,(i%2)!=0,paused);
            run(project,device.Get(),i,(i%2)==0,paused);
        }
    } catch(const std::exception& error) {std::cerr<<error.what()<<'\n';return 1;}
    CoUninitialize();
}
