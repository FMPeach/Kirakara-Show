#include "host_hud_blitter.h"
#include <d2d1_1.h>
#include <d3d11.h>
#include <dxgi.h>
#include <wrl/client.h>

#include <array>
#include <algorithm>
#include <initializer_list>

using Microsoft::WRL::ComPtr;
struct HostHudBlitter::Impl {
    ComPtr<ID2D1DeviceContext> context;
    ComPtr<ID3D11Texture2D> source;
    ComPtr<ID2D1Bitmap1> bitmap;
};
HostHudBlitter::HostHudBlitter() : impl_(std::make_unique<Impl>()) {}
HostHudBlitter::~HostHudBlitter() = default;
void HostHudBlitter::reset() { impl_ = std::make_unique<Impl>(); }
bool HostHudBlitter::draw(void* target, const HostHudFrame& card,
        const kirakara::show::win32::PixelRect* clip, bool respect_transform) {
    if (!card.visible) return true;
    auto* context = static_cast<ID2D1DeviceContext*>(target);
    auto* texture = static_cast<ID3D11Texture2D*>(card.texture);
    if (!context || !texture) return false;
    auto& p = *impl_;
    if (p.context.Get() != context || p.source.Get() != texture || !p.bitmap) {
        p.bitmap.Reset(); p.context = context; p.source = texture;
        ComPtr<IDXGISurface> surface;
        if (FAILED(texture->QueryInterface(IID_PPV_ARGS(&surface)))
                || FAILED(context->CreateBitmapFromDxgiSurface(surface.Get(), nullptr, &p.bitmap))) return false;
    }
    D2D1_MATRIX_3X2_F transform{}; context->GetTransform(&transform);
    const auto blend = context->GetPrimitiveBlend();
    if (!respect_transform) context->SetTransform(D2D1::Matrix3x2F::Identity());
    context->SetPrimitiveBlend(D2D1_PRIMITIVE_BLEND_SOURCE_OVER);
    context->BeginDraw();
    if (clip) context->PushAxisAlignedClip(D2D1::RectF(float(clip->x),float(clip->y),
        float(clip->x+clip->width),float(clip->y+clip->height)),D2D1_ANTIALIAS_MODE_ALIASED);
    context->DrawBitmap(p.bitmap.Get(), D2D1::RectF(static_cast<float>(card.x),
        static_cast<float>(card.y), static_cast<float>(card.x + card.width),
        static_cast<float>(card.y + card.height)), card.opacity, D2D1_INTERPOLATION_MODE_NEAREST_NEIGHBOR);
    if (clip) context->PopAxisAlignedClip();
    const auto hr = context->EndDraw();
    context->SetPrimitiveBlend(blend); context->SetTransform(transform);
    return SUCCEEDED(hr);
}
namespace {
using kirakara::show::win32::PixelRect;
bool overlaps(const PixelRect& a, const PixelRect& b) {
    return a.width && a.height && b.width && b.height
        && a.x < b.x + b.width && b.x < a.x + a.width
        && a.y < b.y + b.height && b.y < a.y + a.height;
}
}

struct HostHudRetainedBgraLayer::Impl {
    ComPtr<ID2D1DeviceContext> context;
    std::array<HostHudBlitter,3> blitters;
    std::array<HostHudFrame,3> previous;
    kirakara::show::win32::ProgramBackgroundPainter background_painter;
    kirakara::show::win32::StageBackground background;
    const kirakara::show::win32::RecordedDrawing* foreground{};
    std::uint64_t foreground_revision{};
    std::uint64_t program_updates{};
    bool program_pending{};
    bool valid{};
};
HostHudRetainedBgraLayer::HostHudRetainedBgraLayer() : impl_(std::make_unique<Impl>()) {}
HostHudRetainedBgraLayer::~HostHudRetainedBgraLayer() = default;
void HostHudRetainedBgraLayer::reset() { impl_ = std::make_unique<Impl>(); }
std::uint64_t HostHudRetainedBgraLayer::program_updates() const noexcept { return impl_->program_updates; }
void HostHudRetainedBgraLayer::set_program(
        const kirakara::show::win32::StageBackground& background,
        const kirakara::show::win32::RecordedDrawing* foreground) {
    const auto revision=foreground?foreground->revision():0;
    const auto& before=impl_->background;
    const auto& a=before.destination;const auto& b=background.destination;
    const auto& ac=before.clear_color;const auto& bc=background.clear_color;
    if(impl_->program_updates && before.texture==background.texture
        &&a.x==b.x &&a.y==b.y &&a.width==b.width &&a.height==b.height
        &&ac.r==bc.r &&ac.g==bc.g &&ac.b==bc.b &&ac.a==bc.a
        &&impl_->foreground==foreground &&impl_->foreground_revision==revision) return;
    impl_->background=background;
    impl_->foreground=foreground;
    impl_->foreground_revision=revision;
    impl_->program_pending=true;
    ++impl_->program_updates;
}
bool HostHudRetainedBgraLayer::apply(void* target, const HostHudLayers& layers,
        bool clean_changed, bool& changed) {
    changed = false;
    auto* context = static_cast<ID2D1DeviceContext*>(target);
    if (!context) return false;
    auto& p = *impl_;
    if (p.context.Get() != context) {
        p.context = context;
        p.previous={}; p.valid=false;
        for (auto& blitter:p.blitters) blitter.reset();
    }
    const auto old=p.previous;
    const bool program_changed=p.program_pending;
    const std::array next{layers.card, layers.action, layers.announcement};
    std::array dirty{
        clean_changed || program_changed || !old[0].same_pixels(next[0]),
        clean_changed || program_changed || !old[1].same_pixels(next[1]),
        clean_changed || program_changed || !old[2].same_pixels(next[2]),
    };
    if (p.valid && std::none_of(dirty.begin(),dirty.end(),[](bool v){return v;})) return true;
    const auto paint=[&](const PixelRect* clip) {
        for (const auto i:kHostHudBelowProgram)
            if (!p.blitters[i].draw(context,next[i],clip)) return false;
        if (p.foreground && p.foreground->valid() && !p.foreground->draw(context,clip)) return false;
        return p.blitters[1].draw(context,next[1],clip);
    };
    // Invalidate before issuing commands so the next call can repair a partial
    // draw. A failed composition never blesses half of a new layout as cached.
    const bool repair=!p.valid || program_changed;
    p.valid=false;
    if (clean_changed) {
        if (!paint(nullptr)) return false;
    } else {
        std::array<PixelRect,6> regions{}; std::size_t count{};
        if (repair) {
            const auto size=context->GetPixelSize();
            regions[count++]={0,0,size.width,size.height};
        } else for(std::size_t i=0;i<dirty.size();++i) if(dirty[i]) {
            for(const auto& frame:{old[i],next[i]}) if(frame.visible)
                regions[count++]={frame.x,frame.y,frame.width,frame.height};
        }
        // Union intersecting old/new areas, then repaint each disjoint area
        // once. This avoids double alpha when a shorter list crosses the HUD.
        for(std::size_t pass=0;pass<count;++pass) for(std::size_t i=0;i<count;++i)
            for(std::size_t j=i+1;j<count;++j) if(overlaps(regions[i],regions[j])) {
                auto& a=regions[i]; const auto b=regions[j];
                const auto right=std::max(a.x+a.width,b.x+b.width),bottom=std::max(a.y+a.height,b.y+b.height);
                a.x=std::min(a.x,b.x);a.y=std::min(a.y,b.y);a.width=right-a.x;a.height=bottom-a.y;
                regions[j]={};
            }
        for(const auto& region:regions) if(region.width && region.height) {
            if (!p.background_painter.draw(context,p.background,region) || !paint(&region)) return false;
        }
    }
    p.previous=next; p.valid=true; p.program_pending=false; changed=true;
    return true;
}
