#include "kirakara/show/win32/program_region.hpp"

#include <d2d1_1.h>
#include <d3d11.h>
#include <dxgi.h>
#include <wrl/client.h>

using Microsoft::WRL::ComPtr;
namespace kirakara::show::win32 {
struct ProgramBackgroundPainter::Impl {
    ComPtr<ID2D1DeviceContext> context;
    ComPtr<ID3D11Texture2D> source;
    ComPtr<ID2D1Bitmap1> bitmap;
    ComPtr<ID2D1SolidColorBrush> clear;
};
ProgramBackgroundPainter::ProgramBackgroundPainter() : impl_(std::make_unique<Impl>()) {}
ProgramBackgroundPainter::~ProgramBackgroundPainter() = default;
bool ProgramBackgroundPainter::draw(void* native_context, const StageBackground& background,
        const PixelRect& clip) {
    auto* context=static_cast<ID2D1DeviceContext*>(native_context);
    auto* texture=static_cast<ID3D11Texture2D*>(background.texture);
    if (!context) return false;
    auto& p=*impl_;
    if (p.context.Get()!=context) {
        p.context=context; p.bitmap.Reset(); p.source.Reset(); p.clear.Reset();
    }
    if (!p.clear && FAILED(context->CreateSolidColorBrush(D2D1::ColorF(0,0),&p.clear))) return false;
    if (texture && (p.source.Get()!=texture || !p.bitmap)) {
        p.source=texture; p.bitmap.Reset();
        ComPtr<IDXGISurface> surface;
        if (FAILED(texture->QueryInterface(IID_PPV_ARGS(&surface)))
            || FAILED(context->CreateBitmapFromDxgiSurface(surface.Get(),nullptr,&p.bitmap))) return false;
    } else if (!texture) { p.source.Reset(); p.bitmap.Reset(); }
    const auto blend=context->GetPrimitiveBlend();
    const auto bounds=D2D1::RectF(float(clip.x),float(clip.y),float(clip.x+clip.width),float(clip.y+clip.height));
    const auto& color=background.clear_color;
    p.clear->SetColor(D2D1::ColorF(color.r,color.g,color.b,color.a));
    context->BeginDraw();
    context->PushAxisAlignedClip(bounds,D2D1_ANTIALIAS_MODE_ALIASED);
    context->SetPrimitiveBlend(D2D1_PRIMITIVE_BLEND_COPY);
    context->FillRectangle(bounds,p.clear.Get());
    context->SetPrimitiveBlend(D2D1_PRIMITIVE_BLEND_SOURCE_OVER);
    if (p.bitmap) {
        const auto& r=background.destination;
        context->DrawBitmap(p.bitmap.Get(),D2D1::RectF(float(r.x),float(r.y),
            float(r.x+r.width),float(r.y+r.height)),1,D2D1_INTERPOLATION_MODE_LINEAR);
    }
    context->PopAxisAlignedClip();
    const auto result=context->EndDraw();
    context->SetPrimitiveBlend(blend);
    return SUCCEEDED(result);
}
bool ProgramRegion::compose(const D3D11TextureSurface& domain,
        const StageBackground& background, const RecordedDrawing& foreground,
        const PixelRect& rect, DrawUnderlay underlay, void* user) {
    if (!rect.width || !rect.height || !foreground.valid()
        || !surface_.resize_shared_in_resource_domain(domain,rect.width,rect.height)) return false;
    auto* context=static_cast<ID2D1DeviceContext*>(surface_.native_render_target());
    context->SetTransform(D2D1::Matrix3x2F::Translation(-float(rect.x),-float(rect.y)));
    if (!background_.draw(context,background,rect)) return false;
    if (underlay && !underlay(context,user)) return false;
    // Underlay callbacks restore their transform; the recorded commands retain
    // the full-canvas scale. The target itself clips to the small patch.
    if (!foreground.draw(context)) return false;
    context->SetTransform(D2D1::Matrix3x2F::Identity());
    surface_.flush_d2d();
    ++revisions_;
    return true;
}
} // namespace kirakara::show::win32
