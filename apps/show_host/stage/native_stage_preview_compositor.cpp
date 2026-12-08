#include "native_stage_preview_compositor.h"
#include <d2d1_1.h>
#include <d3d11.h>
#include <dxgi.h>
#include <wrl/client.h>
#include <array>

using Microsoft::WRL::ComPtr;
struct NativeStagePreviewCompositor::Impl {
    struct Bitmap {
        ComPtr<ID3D11Texture2D> texture;
        ComPtr<ID2D1Bitmap1> bitmap;
    };
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> immediate;
    ComPtr<ID2D1Factory1> factory;
    ComPtr<ID2D1Device> d2d_device;
    ComPtr<ID2D1DeviceContext> context;
    // Bounded caches: ordinary frame-pool rotation creates no new bitmaps.
    std::array<Bitmap,4> targets,foregrounds;
    std::size_t next_target{},next_foreground{};
    std::uint64_t count{};
    HRESULT error{S_OK};
    bool accept(HRESULT value) { error=value;return SUCCEEDED(value); }

    bool initialize(ID3D11Device* input) {
        if(device.Get()==input && context) return true;
        if(context) context->SetTarget(nullptr);
        targets={};foregrounds={};context.Reset();d2d_device.Reset();factory.Reset();
        immediate.Reset();device=input;next_target=next_foreground=0;
        device->GetImmediateContext(&immediate);
        ComPtr<IDXGIDevice> dxgi;
        D2D1_FACTORY_OPTIONS options{};
        return immediate && accept(device.As(&dxgi))
            && accept(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED,options,factory.GetAddressOf()))
            && accept(factory->CreateDevice(dxgi.Get(),&d2d_device))
            && accept(d2d_device->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE,&context));
    }
    ID2D1Bitmap1* bitmap(std::array<Bitmap,4>& cache,std::size_t& next,
            ID3D11Texture2D* texture,bool target) {
        for(auto& entry:cache) if(entry.texture.Get()==texture && entry.bitmap) return entry.bitmap.Get();
        ComPtr<IDXGISurface> surface;ComPtr<ID2D1Bitmap1> created;
        const auto properties=D2D1::BitmapProperties1(target
            ? D2D1_BITMAP_OPTIONS_TARGET|D2D1_BITMAP_OPTIONS_CANNOT_DRAW : D2D1_BITMAP_OPTIONS_NONE,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM,D2D1_ALPHA_MODE_PREMULTIPLIED),96,96);
        if(!accept(texture->QueryInterface(IID_PPV_ARGS(&surface)))
            || !accept(context->CreateBitmapFromDxgiSurface(surface.Get(),&properties,&created))) return nullptr;
        auto& entry=cache[next++%cache.size()];entry={texture,std::move(created)};
        return entry.bitmap.Get();
    }
    bool compose(const kirakara::show::win32::UnifiedStageProgramFrame& program,void* destination) {
        error=E_INVALIDARG;
        if(!program.valid() || !destination) return false;
        auto* output=static_cast<ID3D11Texture2D*>(destination);
        auto* background=static_cast<ID3D11Texture2D*>(program.background->native_resource);
        auto* foreground=static_cast<ID3D11Texture2D*>(program.foreground->native_resource);
        if(!background || !foreground || output==background || output==foreground) return false;
        ComPtr<ID3D11Device> selected;output->GetDevice(&selected);
        const auto& profile=program.foreground->profile;
        for(auto* input:{output,background,foreground}) {
            ComPtr<ID3D11Device> owner;input->GetDevice(&owner);
            D3D11_TEXTURE2D_DESC desc{};input->GetDesc(&desc);
            if(owner.Get()!=selected.Get() || desc.Format!=DXGI_FORMAT_B8G8R8A8_UNORM
                || desc.Width!=profile.width || desc.Height!=profile.height
                || desc.MipLevels!=1 || desc.ArraySize!=1 || desc.SampleDesc.Count!=1) return false;
        }
        if(!initialize(selected.Get())) return false;
        auto* target=bitmap(targets,next_target,output,true);
        auto* ink=bitmap(foregrounds,next_foreground,foreground,false);
        if(!target || !ink) return false;
        // Replace every pixel while the producer owns the existing mutex.
        immediate->CopyResource(output,background);
        context->SetTarget(target);context->SetDpi(96,96);
        context->SetTransform(D2D1::Matrix3x2F::Identity());
        context->SetPrimitiveBlend(D2D1_PRIMITIVE_BLEND_SOURCE_OVER);
        context->BeginDraw();
        context->DrawBitmap(ink,D2D1::RectF(0,0,float(profile.width),float(profile.height)),
            1,D2D1_INTERPOLATION_MODE_NEAREST_NEIGHBOR);
        // EndDraw submits this D2D batch. ReleaseSync in the caller is the
        // cross-device boundary; Flush outside BeginDraw is invalid here.
        const auto result=context->EndDraw();
        context->SetTarget(nullptr);
        if(!accept(result)) return false;
        ++count;return true;
    }
};
NativeStagePreviewCompositor::NativeStagePreviewCompositor():impl_(std::make_unique<Impl>()) {}
NativeStagePreviewCompositor::~NativeStagePreviewCompositor()=default;
bool NativeStagePreviewCompositor::compose(
        const kirakara::show::win32::UnifiedStageProgramFrame& program,void* destination) {
    return impl_->compose(program,destination);
}
void NativeStagePreviewCompositor::reset() { impl_=std::make_unique<Impl>(); }
std::uint64_t NativeStagePreviewCompositor::compositions() const noexcept { return impl_->count; }
std::int32_t NativeStagePreviewCompositor::last_error() const noexcept { return impl_->error; }
