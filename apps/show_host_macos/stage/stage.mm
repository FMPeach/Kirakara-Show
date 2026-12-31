#include "stage.hpp"
#include "../../show_host_shared/overlay/hud_renderer.hpp"

#import <CoreFoundation/CoreFoundation.h>
#import <CoreVideo/CoreVideo.h>
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>

#include "kirakara/show/config.hpp"
#include "kirakara/show/project_parser.hpp"
#include "kirakara/show/skia/lyric_renderer.hpp"
#include "kirakara/show/skia/song_title_renderer.hpp"

#include <include/core/SkAlphaType.h>
#include <include/core/SkCanvas.h>
#include <include/core/SkColor.h>
#include <include/core/SkColorSpace.h>
#include <include/core/SkColorType.h>
#include <include/core/SkImage.h>
#include <include/core/SkImageInfo.h>
#include <include/core/SkPixmap.h>
#include <include/core/SkRect.h>
#include <include/core/SkSamplingOptions.h>
#include <include/core/SkSurface.h>
#include <include/gpu/GpuTypes.h>
#include <include/gpu/ganesh/GrBackendSurface.h>
#include <include/gpu/ganesh/GrDirectContext.h>
#include <include/gpu/ganesh/GrTypes.h>
#include <include/gpu/ganesh/SkImageGanesh.h>
#include <include/gpu/ganesh/SkSurfaceGanesh.h>
#include <include/gpu/ganesh/mtl/GrMtlBackendContext.h>
#include <include/gpu/ganesh/mtl/GrMtlBackendSurface.h>
#include <include/gpu/ganesh/mtl/GrMtlDirectContext.h>
#include <include/gpu/ganesh/mtl/GrMtlTypes.h>
#include <include/ports/SkCFObject.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <limits>
#include <optional>
#include <string>
#include <utility>

namespace kirakara::show::macos {
namespace {

constexpr std::uint32_t kMinPoolBuffers = 4;

std::optional<std::string> read_local_utf8_file(const std::string& path) {
    const std::filesystem::path fs_path(
        reinterpret_cast<const char8_t*>(path.data()),
        reinterpret_cast<const char8_t*>(path.data() + path.size()));
    std::error_code ec;
    if (!std::filesystem::is_regular_file(fs_path, ec) || ec) {
        return std::nullopt;
    }
    std::ifstream stream(fs_path, std::ios::binary);
    if (!stream.is_open()) {
        return std::nullopt;
    }
    std::string bytes(
        std::istreambuf_iterator<char>{stream},
        std::istreambuf_iterator<char>{});
    if (stream.bad()) {
        return std::nullopt;
    }
    return bytes;
}

SkRect compute_aspect_fit_rect(
        std::uint32_t src_w,
        std::uint32_t src_h,
        std::uint32_t dst_w,
        std::uint32_t dst_h) noexcept {
    if (src_w == 0 || src_h == 0 || dst_w == 0 || dst_h == 0) {
        return SkRect::MakeEmpty();
    }
    const double scale = std::min(
        static_cast<double>(dst_w) / static_cast<double>(src_w),
        static_cast<double>(dst_h) / static_cast<double>(src_h));
    auto out_w = static_cast<std::uint32_t>(
        std::max(1.0, std::round(static_cast<double>(src_w) * scale)));
    auto out_h = static_cast<std::uint32_t>(
        std::max(1.0, std::round(static_cast<double>(src_h) * scale)));
    out_w = std::min(out_w, dst_w);
    out_h = std::min(out_h, dst_h);
    const std::uint32_t x = (dst_w - out_w) / 2U;
    const std::uint32_t y = (dst_h - out_h) / 2U;
    return SkRect::MakeXYWH(
        static_cast<float>(x),
        static_cast<float>(y),
        static_cast<float>(out_w),
        static_cast<float>(out_h));
}

sk_sp<GrDirectContext> make_metal_context(
        id<MTLDevice> device,
        id<MTLCommandQueue> queue) {
    if (!device || !queue) {
        return nullptr;
    }
    GrMtlBackendContext backend{};
    backend.fDevice.retain((__bridge GrMTLHandle)device);
    backend.fQueue.retain((__bridge GrMTLHandle)queue);
    return GrDirectContexts::MakeMetal(backend);
}

}

struct Stage::Impl {
    skia::FontCollection fonts;
    PreparedDocument document;
    AppConfig app_config{default_app_config()};
    skia::LyricRenderer lyric_renderer;
    skia::SongTitleRenderer title_renderer;
    host::HudRenderer hud_renderer;
    host::HudActionRenderer hud_action_renderer;
    host::AnnouncementRenderer announcement_renderer;
    host::HudController hud_controller;
    bool renderers_initialized{};

    id<MTLDevice> device{nil};
    id<MTLCommandQueue> command_queue{nil};
    sk_cfp<CVMetalTextureCacheRef> texture_cache;
    struct BufferPool {
        sk_cfp<CVPixelBufferPoolRef> pool;
        std::uint32_t width{};
        std::uint32_t height{};
    };
    BufferPool pools[2];
    unsigned recent_pool{};
    struct StaticFrame {
        sk_cfp<CVPixelBufferRef> source;
        sk_cfp<CVPixelBufferRef> output;
        double time{};
        host::HudLayers layers;

        bool matches(const Frame& frame, const host::HudLayers& hud) const {
            return output && source.get() == frame.video && time == frame.time &&
                CVPixelBufferGetWidth(output.get()) == frame.width &&
                CVPixelBufferGetHeight(output.get()) == frame.height &&
                layers.card.same_pixels(hud.card) && layers.action.same_pixels(hud.action) &&
                layers.announcement.same_pixels(hud.announcement);
        }
    };
    StaticFrame preview_cache;
    StaticFrame audience_cache;
    sk_sp<GrDirectContext> gr_context;

    ~Impl() {
        @autoreleasepool {
            title_renderer.shutdown();
            lyric_renderer.shutdown();
            hud_renderer.reset();
            hud_action_renderer.reset();
            announcement_renderer.reset();
            if (gr_context) {
#if TARGET_OS_IOS
                gr_context->abandonContext();
#else
                gr_context->flushAndSubmit(GrSyncCpu::kYes);
                gr_context->releaseResourcesAndAbandonContext();
#endif
                gr_context.reset();
            }
            for (auto& entry : pools) entry.pool.reset();
            if (texture_cache) {
                CVMetalTextureCacheFlush(texture_cache.get(), 0);
                texture_cache.reset();
            }
            command_queue = nil;
            device = nil;
        }
    }

    void apply_lyric_fonts() {
        if (!app_config.font_families.empty()) {
            lyric_renderer.set_font_families(app_config.font_families);
        } else if (!app_config.font_family.empty()) {
            lyric_renderer.set_font_family(app_config.font_family);
        }
    }

    bool ensure_renderers() {
        if (renderers_initialized) {
            return true;
        }
        if (!lyric_renderer.initialize(fonts)
                || !title_renderer.initialize(fonts)
                || !hud_renderer.initialize(fonts)
                || !hud_action_renderer.initialize(fonts)
                || !announcement_renderer.initialize(fonts)) {
            return false;
        }
        apply_lyric_fonts();
        renderers_initialized = true;
        return true;
    }

    bool ensure_gpu() {
        if (gr_context && texture_cache && device && command_queue) {
            return true;
        }
        device = MTLCreateSystemDefaultDevice();
        if (!device) {
            return false;
        }
        command_queue = [device newCommandQueue];
        if (!command_queue) {
            device = nil;
            return false;
        }
        CVMetalTextureCacheRef raw_cache = nullptr;
        const CVReturn cache_status = CVMetalTextureCacheCreate(
            kCFAllocatorDefault,
            nullptr,
            device,
            nullptr,
            &raw_cache);
        if (cache_status != kCVReturnSuccess || !raw_cache) {
            command_queue = nil;
            device = nil;
            return false;
        }
        texture_cache.reset(raw_cache);
        gr_context = make_metal_context(device, command_queue);
        if (!gr_context) {
            texture_cache.reset();
            command_queue = nil;
            device = nil;
            return false;
        }
        return true;
    }

    CVPixelBufferPoolRef ensure_pool(std::uint32_t width, std::uint32_t height) {
        for (unsigned i = 0; i < std::size(pools); ++i) {
            const auto& entry = pools[i];
            if (entry.width == width && entry.height == height) {
                recent_pool = i;
                return entry.pool.get();
            }
        }

        NSDictionary* pool_attrs = @{
            (__bridge NSString*)kCVPixelBufferPoolMinimumBufferCountKey: @(kMinPoolBuffers),
        };
        NSDictionary* buffer_attrs = @{
            (__bridge NSString*)kCVPixelBufferPixelFormatTypeKey: @(kCVPixelFormatType_32BGRA),
            (__bridge NSString*)kCVPixelBufferWidthKey: @(width),
            (__bridge NSString*)kCVPixelBufferHeightKey: @(height),
            (__bridge NSString*)kCVPixelBufferIOSurfacePropertiesKey: @{},
            (__bridge NSString*)kCVPixelBufferMetalCompatibilityKey: @YES,
        };
        CVPixelBufferPoolRef raw_pool = nullptr;
        const CVReturn status = CVPixelBufferPoolCreate(
            kCFAllocatorDefault,
            (__bridge CFDictionaryRef)pool_attrs,
            (__bridge CFDictionaryRef)buffer_attrs,
            &raw_pool);
        if (status != kCVReturnSuccess || !raw_pool) {
            return nullptr;
        }
        recent_pool = 1 - recent_pool;
        auto& entry = pools[recent_pool];
        if (entry.pool) CVMetalTextureCacheFlush(texture_cache.get(), 0);
        entry.pool.reset(raw_pool);
        entry.width = width;
        entry.height = height;
        return entry.pool.get();
    }

    bool load(const std::string& lyric) {
        preview_cache = {};
        audience_cache = {};
        if (lyric.empty()) {
            document = {};
            app_config = default_app_config();
            apply_lyric_fonts();
            title_renderer.invalidate_block_cache();
            return true;
        }
        const auto bytes = read_local_utf8_file(lyric);
        if (!bytes.has_value()) {
            return false;
        }
        auto parsed = parse_project_text(*bytes, default_app_config());
        document = std::move(parsed.document);
        app_config = std::move(parsed.config);
        apply_lyric_fonts();
        title_renderer.invalidate_block_cache();
        return true;
    }

    sk_sp<SkImage> import_video_image(
            CVPixelBufferRef video,
            std::uint32_t& out_width,
            std::uint32_t& out_height,
            sk_cfp<CVMetalTextureRef>& out_metal_texture) {
        out_width = 0;
        out_height = 0;
        out_metal_texture.reset();
        if (!video) {
            return nullptr;
        }
        if (CVPixelBufferGetPixelFormatType(video) != kCVPixelFormatType_32BGRA) {
            return nullptr;
        }
        const std::size_t raw_w = CVPixelBufferGetWidth(video);
        const std::size_t raw_h = CVPixelBufferGetHeight(video);
        if (raw_w == 0 || raw_h == 0
                || raw_w > static_cast<std::size_t>(std::numeric_limits<int>::max())
                || raw_h > static_cast<std::size_t>(std::numeric_limits<int>::max())) {
            return nullptr;
        }
        const auto src_w = static_cast<std::uint32_t>(raw_w);
        const auto src_h = static_cast<std::uint32_t>(raw_h);

        NSDictionary* src_attrs = @{
            (__bridge NSString*)kCVMetalTextureUsage: @(MTLTextureUsageShaderRead),
        };
        CVMetalTextureRef raw_cv_tex = nullptr;
        const CVReturn tex_status = CVMetalTextureCacheCreateTextureFromImage(
            kCFAllocatorDefault,
            texture_cache.get(),
            video,
            (__bridge CFDictionaryRef)src_attrs,
            MTLPixelFormatBGRA8Unorm,
            raw_w,
            raw_h,
            0,
            &raw_cv_tex);
        if (tex_status == kCVReturnSuccess && raw_cv_tex) {
            sk_cfp<CVMetalTextureRef> cv_tex(raw_cv_tex);
            id<MTLTexture> mtl_tex = CVMetalTextureGetTexture(cv_tex.get());
            if (mtl_tex) {
                GrMtlTextureInfo mtl_info;
                mtl_info.fTexture.retain((__bridge GrMTLHandle)mtl_tex);
                const GrBackendTexture backend_tex = GrBackendTextures::MakeMtl(
                    static_cast<int>(src_w),
                    static_cast<int>(src_h),
                    skgpu::Mipmapped::kNo,
                    mtl_info);
                auto image = SkImages::BorrowTextureFrom(
                    gr_context.get(),
                    backend_tex,
                    kTopLeft_GrSurfaceOrigin,
                    kBGRA_8888_SkColorType,
                    kOpaque_SkAlphaType,
                    nullptr);
                if (image) {
                    out_width = src_w;
                    out_height = src_h;
                    out_metal_texture = std::move(cv_tex);
                    return image;
                }
            }
        }

        if (CVPixelBufferLockBaseAddress(video, kCVPixelBufferLock_ReadOnly) != kCVReturnSuccess) {
            return nullptr;
        }
        void* base = CVPixelBufferGetBaseAddress(video);
        const std::size_t row_bytes = CVPixelBufferGetBytesPerRow(video);
        sk_sp<SkImage> cpu_image;
        if (base && row_bytes >= raw_w * 4U) {
            const SkImageInfo info = SkImageInfo::Make(
                static_cast<int>(src_w),
                static_cast<int>(src_h),
                kBGRA_8888_SkColorType,
                kOpaque_SkAlphaType);
            const SkPixmap pixmap(info, base, row_bytes);
            cpu_image = SkImages::RasterFromPixmapCopy(pixmap);
        }
        CVPixelBufferUnlockBaseAddress(video, kCVPixelBufferLock_ReadOnly);
        if (cpu_image) {
            out_width = src_w;
            out_height = src_h;
        }
        return cpu_image;
    }

    host::HudLayers build_hud_layers(
            const Frame& frame,
            std::uint32_t width,
            std::uint32_t height) {
        host::HudLayers layers;
        host::HudClockInput clock = frame.clock;
        if (!std::isfinite(clock.monotonic_seconds)) {
            clock.monotonic_seconds = 0.0;
        }
        const host::HudPresentation presentation = hud_controller.update(clock);
        const double hud_now = presentation.monotonic_seconds;
        const auto qr = (frame.hud.qr && frame.hud.qr->valid()) ? frame.hud.qr : nullptr;
        layers.card = hud_renderer.render(
            width,
            height,
            &frame.hud,
            qr,
            true,
            presentation);
        const host::HudActionAppearance appearance =
            host::evaluate_hud_action(&frame.action, hud_now);
        layers.action = hud_action_renderer.render(
            width,
            height,
            layers.card,
            appearance);
        layers.announcement = announcement_renderer.render(
            width,
            height,
            &frame.announcement,
            frame.hud.options.announcement_enabled,
            layers.card,
            hud_now);
        return layers;
    }

    CVPixelBufferRef render(const Frame& frame) {
        if (frame.width == 0 || frame.height == 0) {
            return nullptr;
        }
        if (frame.width > static_cast<unsigned>(std::numeric_limits<int>::max())
                || frame.height > static_cast<unsigned>(std::numeric_limits<int>::max())) {
            return nullptr;
        }

        @autoreleasepool {
            if (!ensure_gpu() || !ensure_renderers()) {
                return nullptr;
            }
            const int max_dim = gr_context->maxRenderTargetSize();
            if (max_dim <= 0
                    || frame.width > static_cast<unsigned>(max_dim)
                    || frame.height > static_cast<unsigned>(max_dim)) {
                return nullptr;
            }
            const auto width = static_cast<std::uint32_t>(frame.width);
            const auto height = static_cast<std::uint32_t>(frame.height);
            const auto hud_layers = frame.audience ? build_hud_layers(frame, width, height) : host::HudLayers{};
            auto& cache = frame.audience ? audience_cache : preview_cache;
            if (frame.static_program && cache.matches(frame, hud_layers)) {
                return CVPixelBufferRetain(cache.output.get());
            }
            cache = {};
            sk_cfp<CVMetalTextureRef> src_cv_tex;
            sk_sp<SkImage> video_image;
            std::uint32_t video_w = 0;
            std::uint32_t video_h = 0;
            if (frame.video) {
                video_image = import_video_image(frame.video, video_w, video_h, src_cv_tex);
                if (!video_image) {
                    return nullptr;
                }
            }

            const auto pool = ensure_pool(width, height);
            if (!pool) {
                return nullptr;
            }

            CVPixelBufferRef raw_output = nullptr;
            if (CVPixelBufferPoolCreatePixelBuffer(
                    kCFAllocatorDefault,
                    pool,
                    &raw_output) != kCVReturnSuccess || !raw_output) {
                return nullptr;
            }
            sk_cfp<CVPixelBufferRef> output_buffer(raw_output);

            NSDictionary* dst_attrs = @{
                (__bridge NSString*)kCVMetalTextureUsage:
                    @(MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead),
            };
            CVMetalTextureRef raw_dst_tex = nullptr;
            if (CVMetalTextureCacheCreateTextureFromImage(
                    kCFAllocatorDefault,
                    texture_cache.get(),
                    output_buffer.get(),
                    (__bridge CFDictionaryRef)dst_attrs,
                    MTLPixelFormatBGRA8Unorm,
                    width,
                    height,
                    0,
                    &raw_dst_tex) != kCVReturnSuccess || !raw_dst_tex) {
                return nullptr;
            }
            sk_cfp<CVMetalTextureRef> dst_cv_tex(raw_dst_tex);
            id<MTLTexture> dst_mtl_tex = CVMetalTextureGetTexture(dst_cv_tex.get());
            if (!dst_mtl_tex) {
                return nullptr;
            }

            GrMtlTextureInfo dst_mtl_info;
            dst_mtl_info.fTexture.retain((__bridge GrMTLHandle)dst_mtl_tex);
            const GrBackendTexture dst_backend_tex = GrBackendTextures::MakeMtl(
                static_cast<int>(width),
                static_cast<int>(height),
                skgpu::Mipmapped::kNo,
                dst_mtl_info);
            sk_sp<SkSurface> surface = SkSurfaces::WrapBackendTexture(
                gr_context.get(),
                dst_backend_tex,
                kTopLeft_GrSurfaceOrigin,
                0,
                kBGRA_8888_SkColorType,
                nullptr,
                nullptr);
            if (!surface) {
                const GrBackendRenderTarget dst_backend_rt = GrBackendRenderTargets::MakeMtl(
                    static_cast<int>(width),
                    static_cast<int>(height),
                    dst_mtl_info);
                surface = SkSurfaces::WrapBackendRenderTarget(
                    gr_context.get(),
                    dst_backend_rt,
                    kTopLeft_GrSurfaceOrigin,
                    kBGRA_8888_SkColorType,
                    nullptr,
                    nullptr);
            }
            if (!surface || !surface->getCanvas()) {
                return nullptr;
            }

            SkCanvas* canvas = surface->getCanvas();
            canvas->resetMatrix();
            canvas->clear(SK_ColorBLACK);

            if (video_image) {
                const SkRect dst_rect = compute_aspect_fit_rect(video_w, video_h, width, height);
                if (!dst_rect.isEmpty()) {
                    const bool exact = video_w == static_cast<std::uint32_t>(dst_rect.width())
                        && video_h == static_cast<std::uint32_t>(dst_rect.height());
                    const SkSamplingOptions sampling(
                        exact ? SkFilterMode::kNearest : SkFilterMode::kLinear);
                    canvas->drawImageRect(video_image, dst_rect, sampling);
                }
            }

            if (frame.audience) {
                canvas->resetMatrix();
                if (!host::draw_hud_below_program(canvas, hud_layers)) {
                    return nullptr;
                }
            }

            const double media_time = std::isfinite(frame.time) ? frame.time : 0.0;
            if (!document.lines.empty()) {
                canvas->resetMatrix();
                if (!lyric_renderer.attach_canvas(canvas, width, height, 1.0F)) {
                    return nullptr;
                }
                if (!lyric_renderer.render_overlay(
                        document,
                        media_time,
                        app_config.engine,
                        app_config.style)) {
                    return nullptr;
                }
            }

            if (app_config.song_title.enabled && !app_config.song_title.blocks.empty()) {
                canvas->resetMatrix();
                if (!title_renderer.attach_canvas(canvas, width, height, 1.0F)) {
                    return nullptr;
                }
                if (!title_renderer.render(
                        app_config.song_title,
                        media_time,
                        app_config.engine.fade_duration)) {
                    return nullptr;
                }
            }

            if (frame.audience) {
                canvas->resetMatrix();
                if (!host::draw_hud_above_program(canvas, hud_layers)) {
                    return nullptr;
                }
            }

            gr_context->flushAndSubmit(surface.get(), GrSyncCpu::kYes);
            surface.reset();
            video_image.reset();
            src_cv_tex.reset();
            dst_cv_tex.reset();
            CVMetalTextureCacheFlush(texture_cache.get(), 0);
            if (frame.static_program) {
                cache.source.retain(frame.video);
                cache.output.retain(output_buffer.get());
                cache.time = frame.time;
                cache.layers = hud_layers;
            }
            return output_buffer.release();
        }
    }
};

Stage::Stage(const skia::FontCollection& fonts) : impl_(std::make_unique<Impl>()) {
    impl_->fonts = fonts;
}
Stage::~Stage() = default;
Stage::Stage(Stage&&) noexcept = default;
Stage& Stage::operator=(Stage&&) noexcept = default;

bool Stage::load(const std::string& lyric) {
    return impl_ && impl_->load(lyric);
}

CVPixelBufferRef Stage::render(const Frame& frame) {
    return impl_ ? impl_->render(frame) : nullptr;
}

}
