#include "physical_hud_output.h"
#include "host_hud_renderer.h"

#include <windows.h>
#include <d3d11.h>
#include <dcomp.h>
#include <dxgi1_2.h>
#include <wrl/client.h>

#include <array>
#include <cmath>
#include <utility>

using Microsoft::WRL::ComPtr;
using kirakara::show::win32::UnifiedStageProgramFrame;

struct PhysicalHudOutput::Impl {
    struct Layer {
        ComPtr<IDCompositionVisual> visual;
        ComPtr<IDCompositionSurface> surface;
        ComPtr<IDCompositionEffectGroup> opacity_effect;
        ComPtr<ID3D11Texture2D> source;
        std::uint32_t width{}, height{}, x{}, y{};
        std::uint64_t revision{}, generation{};
        float opacity{1};
        bool visible{}, has_content{}, effect_attached{};
    };

    HWND window{};
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    ComPtr<IDCompositionDevice> composition;
    ComPtr<IDCompositionTarget> target;
    ComPtr<IDCompositionVisual> root;
    // Bottom to top: video, ticker, card, program ink, action.
    std::array<Layer, 5> layers;
    UnifiedStageProgramFrame program;
    HostHudLayers hud;
    std::array<ComPtr<ID3D11Texture2D>,3> accepted_hud_sources;
    std::uint32_t width{}, height{}, canvas_width{}, canvas_height{};
    std::uint64_t submitted{}, submitted_program{}, revision{};
    bool force_upload{}, transform_dirty{};
    HRESULT error{S_OK};

    bool check(HRESULT hr) noexcept {
        error = hr;
        if (FAILED(hr)) force_upload = true;
        return SUCCEEDED(hr);
    }

    void shutdown() noexcept {
        if (target) {
            target->SetRoot(nullptr);
            if (composition) composition->Commit();
        }
        program = {}; hud = {}; accepted_hud_sources = {}; layers = {};
        root.Reset(); target.Reset(); composition.Reset();
        context.Reset(); device.Reset();
        window = nullptr; width = height = canvas_width = canvas_height = 0;
        submitted = submitted_program = 0; force_upload = transform_dirty = false;
    }

    bool initialize(HWND hwnd, ID3D11Device* requested_device) {
        if (!hwnd || !requested_device) return check(E_INVALIDARG);
        if (window == hwnd && device.Get() == requested_device && target) return true;
        shutdown();
        window = hwnd; device = requested_device;
        device->GetImmediateContext(&context);
        ComPtr<IDXGIDevice> dxgi;
        if (!context || !check(device.As(&dxgi))
                || !check(DCompositionCreateDevice(dxgi.Get(),
                    IID_PPV_ARGS(&composition)))
                || !check(composition->CreateTargetForHwnd(hwnd, TRUE, &target))
                || !check(composition->CreateVisual(&root))
                || !check(target->SetRoot(root.Get()))) {
            shutdown(); return false;
        }
        for (auto& layer : layers)
            if (!check(composition->CreateVisual(&layer.visual))) { shutdown(); return false; }
        RECT rect{}; GetClientRect(hwnd, &rect);
        width = std::max<LONG>(1, rect.right - rect.left);
        height = std::max<LONG>(1, rect.bottom - rect.top);
        transform_dirty = true; ++revision;
        return check(composition->Commit());
    }

    bool upload(Layer& layer, ID3D11Texture2D* source, const D3D11_TEXTURE2D_DESC& desc) {
        if (!layer.surface || layer.width != desc.Width || layer.height != desc.Height) {
            ComPtr<IDCompositionSurface> replacement;
            if (!check(composition->CreateSurface(desc.Width, desc.Height, desc.Format,
                    DXGI_ALPHA_MODE_PREMULTIPLIED, &replacement))
                    || !check(layer.visual->SetContent(replacement.Get()))) return false;
            layer.surface = std::move(replacement);
            layer.width = desc.Width; layer.height = desc.Height;
        }
        ComPtr<IDXGISurface> update;
        POINT offset{};
        if (!check(layer.surface->BeginDraw(nullptr, IID_PPV_ARGS(&update), &offset))) return false;
        ComPtr<IDXGISurface2> surface2;
        ComPtr<ID3D11Texture2D> destination;
        UINT subresource{};
        auto result = update.As(&surface2);
        if (SUCCEEDED(result)) result = surface2->GetResource(IID_PPV_ARGS(&destination), &subresource);
        if (SUCCEEDED(result)) {
            const D3D11_BOX box{0, 0, 0, desc.Width, desc.Height, 1};
            context->CopySubresourceRegion(destination.Get(), subresource,
                UINT(offset.x), UINT(offset.y), 0, source, 0, &box);
        }
        // The returned surface/offset belongs only to this update. No readback,
        // context Flush or GPU wait is introduced in the presentation path.
        const auto ended = layer.surface->EndDraw();
        return check(FAILED(result) ? result : ended);
    }

    bool update(Layer& layer, const HostHudFrame& frame, std::uint64_t generation,
            bool& dirty, bool& order_dirty, std::uint64_t& uploads) {
        if (!frame.visible) {
            if (layer.visible) { layer.visible = false; dirty = order_dirty = true; }
            return true;
        }
        auto* texture = static_cast<ID3D11Texture2D*>(frame.texture);
        if (!texture || !std::isfinite(frame.opacity) || frame.opacity < 0 || frame.opacity > 1)
            return check(E_INVALIDARG);
        if (force_upload || !layer.has_content || layer.source.Get() != texture
                || layer.revision != frame.revision || layer.generation != generation) {
            ComPtr<ID3D11Device> input_device; texture->GetDevice(&input_device);
            D3D11_TEXTURE2D_DESC desc{}; texture->GetDesc(&desc);
            if (input_device.Get() != device.Get() || desc.Format != DXGI_FORMAT_B8G8R8A8_UNORM
                    || desc.SampleDesc.Count != 1 || desc.MipLevels != 1 || desc.ArraySize != 1)
                return check(E_INVALIDARG);
            if (!upload(layer, texture, desc)) return false;
            layer.source = texture; layer.revision = frame.revision;
            layer.generation = generation; layer.has_content = true;
            ++uploads; dirty = true;
        }
        if (layer.opacity != frame.opacity) {
            if (frame.opacity < 1) {
                if (!layer.opacity_effect
                        && !check(composition->CreateEffectGroup(&layer.opacity_effect))) return false;
                if (!check(layer.opacity_effect->SetOpacity(frame.opacity))) return false;
                if (!layer.effect_attached
                        && !check(layer.visual->SetEffect(layer.opacity_effect.Get()))) return false;
                layer.effect_attached = true;
            } else if (layer.effect_attached) {
                if (!check(layer.visual->SetEffect(nullptr))) return false;
                layer.effect_attached = false;
            }
            layer.opacity = frame.opacity; dirty = true;
        }
        if (layer.x != frame.x || layer.y != frame.y) {
            if (!check(layer.visual->SetOffsetX(float(frame.x)))
                    || !check(layer.visual->SetOffsetY(float(frame.y)))) return false;
            layer.x = frame.x; layer.y = frame.y; dirty = true;
        }
        if (!layer.visible) { layer.visible = true; dirty = order_dirty = true; }
        return true;
    }

    bool present(const UnifiedStageProgramFrame& candidate, const HostHudLayers& next_hud) {
        if (!target) return check(E_HANDLE);
        if (candidate.valid()) {
            const auto& a = candidate.background->profile;
            const auto& b = candidate.foreground->profile;
            if (a.width != b.width || a.height != b.height
                    || a.pixel_format != b.pixel_format
                    || candidate.background->timing.generation != candidate.timing.generation
                    || candidate.foreground->timing.generation != candidate.timing.generation)
                return check(E_INVALIDARG);
            if (canvas_width != a.width || canvas_height != a.height) {
                canvas_width = a.width; canvas_height = a.height; transform_dirty = true;
            }
        }
        HostHudFrame background, foreground;
        if (candidate.valid()) {
            const auto& a = *candidate.background.get();
            const auto& b = *candidate.foreground.get();
            background = {a.native_resource, 0, 0, a.profile.width, a.profile.height, a.timing.frame_id, true};
            foreground = {b.native_resource, 0, 0, b.profile.width, b.profile.height, b.timing.frame_id, true};
        }
        const std::array frames{background, next_hud.announcement, next_hud.card, foreground, next_hud.action};
        bool dirty = force_upload, order_dirty = force_upload;
        std::uint64_t uploads{}, program_uploads{};
        for (std::size_t i = 0; i < layers.size(); ++i) {
            const auto generation = candidate.valid() && (i == 0 || i == 3) ? candidate.timing.generation : 0;
            const auto before=uploads;
            if (!update(layers[i], frames[i], generation, dirty, order_dirty, uploads)) return false;
            if(i==0 || i==3) program_uploads+=uploads-before;
        }
        if (order_dirty) {
            if (!check(root->RemoveAllVisuals())) return false;
            IDCompositionVisual* previous{};
            for (auto& layer : layers) if (layer.visible) {
                if (!check(root->AddVisual(layer.visual.Get(), TRUE, previous))) return false;
                previous = layer.visual.Get();
            }
            dirty = true;
        }
        if (transform_dirty) {
            const float x = canvas_width ? float(width) / canvas_width : 1;
            const float y = canvas_height ? float(height) / canvas_height : 1;
            const D2D_MATRIX_3X2_F matrix{x,0,0,y,0,0};
            if (!check(root->SetTransform(matrix))) return false;
            dirty = true;
        }
        if (dirty && !check(composition->Commit())) return false;
        // Only complete commits update accepted identity and read leases.
        const std::array accepted_frames{next_hud.card,next_hud.action,next_hud.announcement};
        for(std::size_t i=0;i<accepted_frames.size();++i) {
            auto* texture=accepted_frames[i].visible
                ? static_cast<ID3D11Texture2D*>(accepted_frames[i].texture):nullptr;
            if(accepted_hud_sources[i].Get()!=texture) accepted_hud_sources[i]=texture;
        }
        program = candidate; hud = next_hud; submitted += uploads;
        submitted_program+=program_uploads;
        force_upload = transform_dirty = false;
        return check(S_OK);
    }

    bool resize(std::uint32_t w, std::uint32_t h) {
        if (!w || !h) return check(E_INVALIDARG);
        if (width != w || height != h) {
            width = w; height = h; transform_dirty = true; ++revision;
        }
        return true;
    }

    bool recover() {
        if (!window || !device) return false;
        const auto hwnd = window;
        auto retained_device = device;
        const auto retained_program = program;
        const auto retained_hud = hud;
        // Tentative layer metadata may already refer to newer tiles. Pin the
        // accepted tiles independently until recovery has copied them again.
        const auto retained_hud_sources=accepted_hud_sources;
        shutdown();
        return initialize(hwnd, retained_device.Get()) && present(retained_program, retained_hud);
    }
};

PhysicalHudOutput::PhysicalHudOutput() : impl_(std::make_unique<Impl>()) {}
PhysicalHudOutput::~PhysicalHudOutput() { impl_->shutdown(); }
bool PhysicalHudOutput::initialize(void* hwnd, void* device) {
    return impl_->initialize(static_cast<HWND>(hwnd), static_cast<ID3D11Device*>(device));
}
bool PhysicalHudOutput::present(const HostHudLayers& layers) {
    if (!impl_->target) return !layers.card.visible && !layers.action.visible && !layers.announcement.visible;
    return impl_->present(impl_->program, layers);
}
bool PhysicalHudOutput::present_program(const UnifiedStageProgramFrame& program, const HostHudLayers& layers) {
    return program.valid() && impl_->present(program, layers);
}
bool PhysicalHudOutput::resize(std::uint32_t w, std::uint32_t h) { return impl_->resize(w,h); }
bool PhysicalHudOutput::recover_output() { return impl_->recover(); }
std::uint64_t PhysicalHudOutput::output_revision() const noexcept { return impl_->revision; }
kirakara::show::StageFrameTiming PhysicalHudOutput::last_timing() const noexcept { return impl_->program.timing; }
UnifiedStageProgramFrame PhysicalHudOutput::program_frame() const noexcept { return impl_->program; }
void PhysicalHudOutput::shutdown() noexcept { impl_->shutdown(); }
bool PhysicalHudOutput::initialized() const noexcept { return impl_->target != nullptr; }
std::uint64_t PhysicalHudOutput::submissions() const noexcept { return impl_->submitted; }
std::uint64_t PhysicalHudOutput::program_submissions() const noexcept { return impl_->submitted_program; }
std::int32_t PhysicalHudOutput::last_error() const noexcept { return impl_->error; }
