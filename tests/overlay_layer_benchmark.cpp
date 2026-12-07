#include "overlay_test_fixture.h"
#include "hud_test_image.h"
#include "../apps/show_host/overlay/host_announcement_renderer.h"
#include "../apps/show_host/overlay/host_hud_program_layers.h"
#include "../apps/show_host/overlay/host_hud_blitter.h"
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
    double end() {
        context->End(finish.Get());context->End(disjoint.Get());context->Flush();
        D3D11_QUERY_DATA_TIMESTAMP_DISJOINT data{};
        read(disjoint.Get(),&data,sizeof(data));
        UINT64 a{},b{};
        read(start.Get(),&a,sizeof(a));read(finish.Get(),&b,sizeof(b));
        return data.Disjoint || !data.Frequency || b<a ? -1.0 : double(b-a)*1000.0/double(data.Frequency);
    }
};
double percentile(std::vector<double> values,double fraction) {
    if(values.empty()) return -1;
    std::sort(values.begin(),values.end());return values[std::min(values.size()-1,std::size_t(values.size()*fraction))];
}
void run(const ProjectParseResult& project,ID3D11Device* selected,int round,bool layered,bool paused) {
    const auto seconds=number(L"KIRAKARA_LAYER_BENCH_SECONDS",60);
    const auto warm=number(L"KIRAKARA_LAYER_BENCH_WARM",15);
    const auto anchor=number(L"KIRAKARA_LAYER_TEST_TIME",119.92);
    UnifiedStageRenderer renderer;
    check(renderer.configure({StageOutputRole::physical_display,1920,1080},3,selected),"renderer");
    auto preview=renderer.subscribe();auto* device=static_cast<ID3D11Device*>(renderer.native_d3d_device());
    D3D11TextureSurface video,output;
    check(video.resize_on_device(device,1920,1080)&&output.resize_on_device(device,1920,1080),"surfaces");
    video.begin_draw();video.clear({.12F,.18F,.24F,1});check(video.end_draw(),"background");video.flush_d2d();
    HostHudState state;state.options={true,true,true};state.network_name=L"测试网络";state.network_wifi=true;
    state.current={L"多行歌词示例",L"演唱者"};state.queue.resize(4,{L"待播歌曲",L"演唱者"});
    const auto qr=make_hud_test_image();HostHudRenderer cards;HostHudActionRenderer actions;
    HostAnnouncementRenderer ticker;HostAnnouncementText text{1,true,L"欢迎使用 Kirakara！　·　当前播放：多行歌词　·　下一首：待播歌曲"};
    HostHudProgramLayers regions;HostHudBlitter strip,card,action;
    GpuTimer timer(device);
    ComPtr<ID3D11DeviceContext> copy;device->GetImmediateContext(&copy);
    StageFrameLease frame;std::uint64_t index{};
    std::vector<double> cpu,gpu;cpu.reserve(std::size_t(seconds*61));gpu.reserve(cpu.capacity());
    Usage before;std::uint64_t start_compositions{},start_frames{},card_rasters{};
    const auto start=Clock::now();const auto sample=start+std::chrono::duration<double>(warm);
    const auto finish=sample+std::chrono::duration<double>(seconds);
    while(Clock::now()<finish) {
        const bool measured=Clock::now()>=sample;
        if(measured && cpu.empty()) {
            before=Usage{};start_compositions=regions.compositions();start_frames=renderer.rendered_frames();
            card_rasters=cards.rasterizations();
        }
        const auto elapsed=std::chrono::duration<double>(Clock::now()-start).count();
        timer.begin();const auto began=Clock::now();
        if(!paused || !frame) {
            const double time=anchor+std::fmod(index/60.0,.2);
            check(renderer.render({.timing={1,index,std::int64_t(time*10000000),166667},.project_time=time,
                .video_texture=video.native_texture(),.video_width=1920,.video_height=1080,
                .video_identity={true,1,index/2,1920,1080},.lyrics=&project.document,.config=&project.config,
                .record_program=layered})==UnifiedStageRenderResult::published,"program render");
            frame=preview.take_latest();check(bool(frame),"program publication");
        }
        HostHudLayers layers;
        layers.card=cards.render(device,1920,1080,&state,qr,true,{false,1,1,10000+elapsed,false});
        layers.action=actions.render(device,1920,1080,layers.card,{HostHudAction::pause,1});
        layers.announcement=ticker.render(device,1920,1080,&text,true,layers.card,10000+elapsed);
        if(layered) check(regions.apply(renderer.program_drawing(),layers),"audience regions");
        copy->CopyResource(static_cast<ID3D11Texture2D*>(output.native_texture()),
            static_cast<ID3D11Texture2D*>(frame->native_resource));
        check(strip.draw(output.native_render_target(),layers.announcement)
            &&card.draw(output.native_render_target(),layers.card)
            &&action.draw(output.native_render_target(),layers.action),"output stack");
        output.flush_d2d();
        const auto ms=std::chrono::duration<double,std::milli>(Clock::now()-began).count();
        const auto gpu_ms=timer.end();
        if(measured) {cpu.push_back(ms);if(gpu_ms>=0)gpu.push_back(gpu_ms);}
        ++index;
        std::this_thread::sleep_until(start+std::chrono::duration<double>(index/60.0));
    }
    const Usage after;
    std::cout<<"round="<<round<<" layered="<<layered<<" paused="<<paused<<" frames="<<cpu.size()
        <<" cpu_mean_ms="<<std::accumulate(cpu.begin(),cpu.end(),0.0)/std::max<std::size_t>(1,cpu.size())
        <<" cpu_p95="<<percentile(cpu,.95)<<" cpu_p99="<<percentile(cpu,.99)
        <<" gpu_mean_ms="<<std::accumulate(gpu.begin(),gpu.end(),0.0)/std::max<std::size_t>(1,gpu.size())
        <<" gpu_p95="<<percentile(gpu,.95)<<" gpu_samples="<<gpu.size()
        <<" clean_frames="<<renderer.rendered_frames()-start_frames
        <<" patches="<<regions.compositions()-start_compositions
        <<" card_raster_delta="<<cards.rasterizations()-card_rasters
        <<" private_delta="<<static_cast<long long>(after.bytes)-static_cast<long long>(before.bytes)
        <<" handles_delta="<<static_cast<long long>(after.handles)-before.handles<<'\n'<<std::flush;
    std::cout<<"process_cpu_one_core_percent="<<double(after.cpu_ticks-before.cpu_ticks)/100000.0/seconds<<'\n'<<std::flush;
    check(!paused || renderer.rendered_frames()==1,"paused overlay must not drive clean frames");
    check(cards.rasterizations()==1,"static QR remains cached");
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
