#include "kirakara/show/win32/recorded_drawing.hpp"
#include "kirakara/show/win32/stage_compositor.hpp"

#include <d2d1_1.h>
#include <wrl/client.h>
#include <cmath>

using Microsoft::WRL::ComPtr;

namespace kirakara::show::win32 {
struct RecordedDrawing::Impl {
    ComPtr<ID2D1DeviceContext> context;
    ComPtr<ID2D1Image> target;
    ComPtr<ID2D1CommandList> pending, drawing;
    D2D1_RECT_F bounds{};
    std::uint64_t revision{};

    void cancel() noexcept {
        if (context) context->SetTarget(target.Get());
        context.Reset();
        target.Reset();
        pending.Reset();
    }
};

RecordedDrawing::RecordedDrawing() : impl_(std::make_unique<Impl>()) {}
RecordedDrawing::~RecordedDrawing() { impl_->cancel(); }

bool RecordedDrawing::begin(void* native_context) {
    auto* context = static_cast<ID2D1DeviceContext*>(native_context);
    if (!context || impl_->context) return false;
    ComPtr<ID2D1CommandList> next;
    if (FAILED(context->CreateCommandList(&next))) return false;
    impl_->context = context;
    context->GetTarget(&impl_->target);
    impl_->pending = std::move(next);
    context->SetTarget(impl_->pending.Get());
    return true;
}

bool RecordedDrawing::finish() {
    auto& p = *impl_;
    if (!p.context || !p.pending) return false;
    p.context->SetTarget(p.target.Get());
    auto next = std::move(p.pending);
    D2D1_RECT_F bounds{};
    const auto closed = next->Close();
    const auto measured = SUCCEEDED(closed)
        ? p.context->GetImageLocalBounds(next.Get(), &bounds) : closed;
    p.cancel();
    if (FAILED(measured)) {
        reset();
        return false;
    }
    p.drawing = std::move(next);
    p.bounds = bounds;
    ++p.revision;
    return true;
}

void RecordedDrawing::cancel() noexcept { impl_->cancel(); }
void RecordedDrawing::reset() noexcept {
    impl_->cancel();
    impl_->drawing.Reset();
    impl_->bounds = {};
    ++impl_->revision;
}

bool RecordedDrawing::draw(void* native_context, const PixelRect* clip) const {
    auto* context = static_cast<ID2D1DeviceContext*>(native_context);
    if (!context || !impl_->drawing) return false;
    context->BeginDraw();
    if (clip) context->PushAxisAlignedClip(D2D1::RectF(float(clip->x),float(clip->y),
        float(clip->x+clip->width),float(clip->y+clip->height)),D2D1_ANTIALIAS_MODE_ALIASED);
    context->DrawImage(impl_->drawing.Get());
    if (clip) context->PopAxisAlignedClip();
    return SUCCEEDED(context->EndDraw());
}

bool RecordedDrawing::intersects(float x, float y, float width, float height) const noexcept {
    const auto& b = impl_->bounds;
    return impl_->drawing && width > 0 && height > 0
        && b.left < x + width && b.right > x && b.top < y + height && b.bottom > y;
}
std::uint64_t RecordedDrawing::revision() const noexcept { return impl_->revision; }
bool RecordedDrawing::valid() const noexcept { return impl_->drawing != nullptr; }
} // namespace kirakara::show::win32
