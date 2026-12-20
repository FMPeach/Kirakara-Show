#include "hud_renderer.hpp"
#include "font_resolver.hpp"
#include "hud_icons.hpp"
#include "hud_text.hpp"
#include "skia_compat.hpp"

#include <include/codec/SkCodec.h>
#include <include/codec/SkPngDecoder.h>
#include <include/core/SkBlendMode.h>
#include <include/core/SkCanvas.h>
#include <include/core/SkColor.h>
#include <include/core/SkData.h>
#include <include/core/SkImage.h>
#include <include/core/SkImageInfo.h>
#include <include/core/SkPaint.h>
#include <include/core/SkPixmap.h>
#include <include/core/SkRRect.h>
#include <include/core/SkRect.h>
#include <include/core/SkSamplingOptions.h>
#include <include/core/SkShader.h>
#include <include/core/SkSurface.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cwctype>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace kirakara::show::host {
namespace {

SkColor rgba_color(U8CPU r, U8CPU g, U8CPU b, float alpha = 1.0F) noexcept {
    const auto a = static_cast<U8CPU>(
        std::lround(std::clamp(alpha, 0.0F, 1.0F) * 255.0F));
    return SkColorSetARGB(a, r, g, b);
}

sk_sp<SkSurface> make_hud_surface(std::uint32_t width, std::uint32_t height) {
    if (width == 0 || height == 0) return nullptr;
    const auto info = SkImageInfo::Make(
        static_cast<int>(width),
        static_cast<int>(height),
        kN32_SkColorType,
        kPremul_SkAlphaType);
    return SkSurfaces::Raster(info);
}

sk_sp<SkImage> decode_qr_png(const HudQrImage& input) {
    if (!input.valid()) return nullptr;
    auto data = SkData::MakeWithCopy(input.png.data(), input.png.size());
    if (!data || !SkPngDecoder::IsPng(data->data(), data->size())) return nullptr;
    SkCodec::Result result = SkCodec::kErrorInInput;
    auto codec = SkPngDecoder::Decode(std::move(data), &result);
    if (!codec || result != SkCodec::kSuccess) return nullptr;
    const SkImageInfo dims = codec->getInfo();
    if (dims.width() != static_cast<int>(input.pixel_size)
            || dims.height() != static_cast<int>(input.pixel_size)) {
        return nullptr;
    }
    const auto target_info = SkImageInfo::Make(
        dims.width(), dims.height(), kN32_SkColorType, kPremul_SkAlphaType);
    auto surface = SkSurfaces::Raster(target_info);
    if (!surface) return nullptr;
    SkPixmap pixmap;
    if (!surface->peekPixels(&pixmap)) return nullptr;
    if (codec->getPixels(pixmap) != SkCodec::kSuccess) return nullptr;
    return surface->makeImageSnapshot();
}

constexpr float kActionTileSide = 128.0F;
constexpr float kActionTileGap = 24.0F;

struct ActionTileDesign {
    std::wstring_view label;
    std::optional<detail::HudIcon> icon;
    std::wstring_view symbol{};
};

constexpr std::array<ActionTileDesign, 11> kActionTiles{{
    {L"播放", detail::HudIcon::play, {}},
    {L"暂停", detail::HudIcon::pause, {}},
    {L"重唱", detail::HudIcon::replay, {}},
    {L"切歌", detail::HudIcon::skip, {}},
    {L"原唱", detail::HudIcon::vocal, {}},
    {L"伴奏", detail::HudIcon::accompaniment, {}},
    {L"音量＋", detail::HudIcon::volume_up, {}},
    {L"音量－", detail::HudIcon::volume_down, {}},
    {L"升调", std::nullopt, L"\u266f"},
    {L"降调", std::nullopt, L"\u266d"},
    {L"正在缓冲", std::nullopt, {}},
}};

static_assert(kActionTiles.size() == static_cast<std::size_t>(HudAction::buffering));

}

bool draw_hud_frame(void* skia_canvas, const HudFrame& frame) {
    if (!skia_canvas) return false;
    if (!frame.visible || !frame.skia_image || frame.opacity <= 0.0F
            || frame.width == 0 || frame.height == 0) {
        return true;
    }
    auto* canvas = static_cast<SkCanvas*>(skia_canvas);
    const auto* image = static_cast<const SkImage*>(frame.skia_image);
    SkPaint paint;
    paint.setAntiAlias(true);
    paint.setAlphaf(std::clamp(frame.opacity, 0.0F, 1.0F));
    const SkRect dst = SkRect::MakeXYWH(
        static_cast<float>(frame.x),
        static_cast<float>(frame.y),
        static_cast<float>(frame.width),
        static_cast<float>(frame.height));
    const bool exact_size = image->width() == static_cast<int>(frame.width)
        && image->height() == static_cast<int>(frame.height);
    const SkSamplingOptions sampling(
        exact_size ? SkFilterMode::kNearest : SkFilterMode::kLinear);
    canvas->drawImageRect(image, dst, sampling, &paint);
    return true;
}

bool draw_hud_below_program(void* skia_canvas, const HudLayers& layers) {
    if (!skia_canvas) return false;
    return draw_hud_frame(skia_canvas, layers.announcement)
        && draw_hud_frame(skia_canvas, layers.card);
}

bool draw_hud_above_program(void* skia_canvas, const HudLayers& layers) {
    if (!skia_canvas) return false;
    return draw_hud_frame(skia_canvas, layers.action);
}

struct HudRenderer::Impl {
    skia::detail::FontResolver font_resolver;
    std::vector<std::wstring> font_families;
    bool initialized{};
    sk_sp<SkSurface> surface;
    sk_sp<SkImage> snapshot;
    sk_sp<SkImage> qr;
    std::shared_ptr<const HudQrImage> image;
    std::wstring network;
    std::vector<HudQueueItem> queue;
    HudQueueItem current;
    detail::HudSvgIcons icons;
    std::uint32_t width{};
    std::uint32_t height{};
    std::uint64_t draws{};
    std::uint64_t progress_draws{};
    int progress_pixels{-1};
    HudFrame frame;
    HudTransition transition;
    bool cached{};
    bool ready{};
    bool queue_mode{};
    bool network_wifi{};
    sk_sp<SkImage> previous_queue;
    sk_sp<SkImage> next_queue;
    double queue_blend_started{};
    float queue_blend_fraction{-1.0F};
    bool queue_blending{};

    bool ensure_initialized(const skia::FontCollection& fonts = {}) {
        if (initialized) return true;
        initialized = font_resolver.initialize(nullptr, fonts);
        return initialized;
    }

    bool capture_queue() {
        previous_queue.reset();
        if (!surface) return false;
        previous_queue = surface->makeImageSnapshot();
        return previous_queue != nullptr;
    }

    bool begin_queue_blend(double now) {
        if (!surface || !previous_queue) return false;
        next_queue = surface->makeImageSnapshot();
        if (!next_queue) return false;
        queue_blend_started = now;
        queue_blend_fraction = -1.0F;
        queue_blending = true;
        return true;
    }

    bool blend_queue(float scale, float fraction) {
        if (!surface || !previous_queue || !next_queue) return false;
        auto* canvas = surface->getCanvas();
        if (!canvas) return false;

        const SkRect rows = SkRect::MakeLTRB(
            std::round(21.0F * scale),
            std::round(80.0F * scale),
            std::round(479.0F * scale),
            static_cast<float>(surface->height()) - std::round(22.0F * scale));

        SkAutoCanvasRestore guard(canvas, true);
        canvas->resetMatrix();
        canvas->clipRect(rows, false);

        SkPaint bg_paint;
        bg_paint.setBlendMode(SkBlendMode::kSrc);
        bg_paint.setColor(rgba_color(14, 18, 26, 0.94F * (1.0F - fraction)));
        canvas->drawRect(rows, bg_paint);

        {
            SkAutoCanvasRestore prev_guard(canvas, true);
            const SkRect prev_clip = SkRect::MakeLTRB(
                rows.left(),
                rows.top(),
                rows.right(),
                static_cast<float>(previous_queue->height()) - std::round(22.0F * scale));
            canvas->clipRect(prev_clip, false);
            SkPaint prev_paint;
            prev_paint.setBlendMode(SkBlendMode::kSrc);
            prev_paint.setAlphaf(1.0F - fraction);
            canvas->drawImage(previous_queue, 0.0F, 0.0F,
                SkSamplingOptions(SkFilterMode::kNearest), &prev_paint);
        }

        SkPaint next_paint;
        next_paint.setBlendMode(SkBlendMode::kPlus);
        next_paint.setAlphaf(fraction);
        canvas->drawImage(next_queue, 0.0F, 0.0F,
            SkSamplingOptions(SkFilterMode::kNearest), &next_paint);

        snapshot = surface->makeImageSnapshot();
        queue_blend_fraction = fraction;
        ++frame.revision;
        return snapshot != nullptr;
    }
};

HudRenderer::HudRenderer() : impl_(std::make_unique<Impl>()) {}
HudRenderer::~HudRenderer() = default;
HudRenderer::HudRenderer(HudRenderer&&) noexcept = default;
HudRenderer& HudRenderer::operator=(HudRenderer&&) noexcept = default;

bool HudRenderer::initialize(const skia::FontCollection& fonts) {
    return impl_ && impl_->ensure_initialized(fonts);
}

void HudRenderer::set_font_families(std::vector<std::wstring> families) {
    if (!impl_) return;
    if (impl_->font_families == families) return;
    impl_->font_families = std::move(families);
    impl_->cached = false;
}

void HudRenderer::reset() {
    if (!impl_) return;
    const auto transition = impl_->transition;
    const auto families = impl_->font_families;
    const auto fonts = impl_->font_resolver.private_fonts();
    const bool was_initialized = impl_->initialized;
    impl_ = std::make_unique<Impl>();
    impl_->transition = transition;
    impl_->font_families = families;
    if (was_initialized) {
        static_cast<void>(impl_->ensure_initialized(fonts));
    }
}

std::uint64_t HudRenderer::rasterizations() const noexcept {
    return impl_ ? impl_->draws : 0;
}

std::uint64_t HudRenderer::progress_updates() const noexcept {
    return impl_ ? impl_->progress_draws : 0;
}

bool HudRenderer::draw(void* skia_canvas) const {
    return impl_ && draw_hud_frame(skia_canvas, impl_->frame);
}

const HudFrame& HudRenderer::render(std::uint32_t width, std::uint32_t height,
        const HudState* state, std::shared_ptr<const HudQrImage> image,
        bool lan_available, HudPresentation presentation) {
    auto& p = *impl_;
    p.frame.visible = false;
    p.frame.animating = false;
    p.frame.layout_ready = false;
    p.frame.scene = HudScene::hidden;
    p.frame.target_scene = HudScene::hidden;
    if (!width || !height || !state) return p.frame;
    if (!p.ensure_initialized()) return p.frame;

    const bool qr_allowed = state->options.qr_enabled && lan_available && image && image->valid();
    const HudScene desired = presentation.queue_visible && state->options.queue_enabled
        ? HudScene::queue
        : qr_allowed ? HudScene::qr : HudScene::hidden;
    const auto appearance = p.transition.update({
        desired,
        presentation.program_instance,
        presentation.monotonic_seconds,
        presentation.transitions_enabled,
        qr_allowed,
        state->options.queue_enabled,
    });
    p.frame.scene = appearance.scene;
    p.frame.target_scene = desired;
    p.frame.opacity = appearance.opacity;
    p.frame.animating = appearance.animating;
    if (appearance.scene == HudScene::hidden) return p.frame;

    const bool queue_mode = appearance.scene == HudScene::queue;
    const float scale = hud_scale(width, height);
    if (scale <= 0.0F) return p.frame;

    const bool has_current = !state->current.title.empty() || !state->current.artist.empty();
    const std::size_t rows = (has_current ? 1U : 0U) + std::max<std::size_t>(1, state->queue.size());
    const float logical_height = queue_mode ? 105.0F + 70.0F * static_cast<float>(rows) : 244.0F;
    const auto card_w = static_cast<std::uint32_t>(std::ceil(500.0F * scale));
    const auto card_h = static_cast<std::uint32_t>(std::ceil(logical_height * scale));
    const bool resized = p.width != width || p.height != height
        || !p.surface
        || static_cast<std::uint32_t>(p.surface->width()) != card_w
        || static_cast<std::uint32_t>(p.surface->height()) != card_h;
    const bool same_image = p.image && image && p.image->revision == image->revision
        && p.image->pixel_size == image->pixel_size && p.image->modules == image->modules;
    const bool image_changed = resized || !same_image;
    const bool queue_changed = queue_mode && (p.queue != state->queue || p.current != state->current);
    const bool changed = resized || !p.cached || p.queue_mode != queue_mode
        || (queue_mode ? queue_changed
            : !same_image || p.network != state->network_name
            || p.network_wifi != state->network_wifi);
    const bool blend_queue = queue_changed && p.ready && p.cached && p.queue_mode
        && desired == HudScene::queue && !appearance.animating && appearance.opacity == 1.0F
        && presentation.transitions_enabled && std::isfinite(presentation.monotonic_seconds)
        && p.width == width && p.height == height && p.capture_queue();

    p.frame.x = width - std::min(width, card_w + static_cast<std::uint32_t>(std::round(kHudRight * scale)));
    p.frame.y = static_cast<std::uint32_t>(std::round(kHudTop * scale));
    p.frame.width = card_w;
    p.frame.height = card_h;

    if (changed) {
        p.queue_blending = false;
        p.ready = false;
        if (resized) {
            p.qr.reset();
            p.snapshot.reset();
            p.previous_queue.reset();
            p.next_queue.reset();
            p.surface = make_hud_surface(card_w, card_h);
            if (!p.surface) return p.frame;
            p.width = width;
            p.height = height;
        }
        auto* canvas = p.surface->getCanvas();
        if (!canvas) return p.frame;

        p.queue_mode = queue_mode;
        p.cached = true;
        p.progress_pixels = -1;
        if (queue_mode) {
            p.queue = state->queue;
            p.current = state->current;
        } else {
            p.image = image;
            p.network = state->network_name;
            p.network_wifi = state->network_wifi;
            if (image_changed) {
                p.qr = decode_qr_png(*image);
                if (!p.qr) return p.frame;
            }
            if (!p.qr || 176.0F * scale < static_cast<float>(image->modules)) {
                return p.frame;
            }
        }

        const float qr_side = queue_mode ? 0.0F : std::round(176.0F * scale);
        const float module_pixels = queue_mode ? 0.0F : qr_side / static_cast<float>(image->modules);
        const float qr_left = std::round(122.0F * scale - qr_side * 0.5F);
        const float qr_top = std::round(122.0F * scale - qr_side * 0.5F);

        canvas->resetMatrix();
        canvas->clear(SK_ColorTRANSPARENT);

        {
            SkAutoCanvasRestore card_guard(canvas, true);
            canvas->scale(scale, scale);

            const SkRRect box = SkRRect::MakeRectXY(
                SkRect::MakeLTRB(1.0F, 1.0F, 499.0F, logical_height - 1.0F), 25.0F, 25.0F);
            SkPaint fill_paint;
            fill_paint.setAntiAlias(true);
            fill_paint.setStyle(SkPaint::kFill_Style);
            fill_paint.setColor(rgba_color(14, 18, 26, 0.94F));
            canvas->drawRRect(box, fill_paint);

            SkPaint border_paint;
            border_paint.setAntiAlias(true);
            border_paint.setStyle(SkPaint::kStroke_Style);
            border_paint.setStrokeWidth(1.0F);
            border_paint.setColor(rgba_color(255, 255, 255, 0.12F));
            canvas->drawRRect(box, border_paint);

            if (queue_mode) {
                detail::draw_hud_text_in_rect(
                    canvas, p.font_resolver, p.font_families,
                    L"待播队列 · UPCOMING", 16.0F,
                    SkRect::MakeLTRB(22.0F, 21.0F, 478.0F, 50.0F),
                    rgba_color(245, 158, 11), 700, false);

                const auto draw_row = [&](const HudQueueItem& item, std::size_t row,
                        const std::wstring& marker, bool playing) {
                    const float y = 84.0F + 70.0F * static_cast<float>(row);
                    const SkRRect row_box = SkRRect::MakeRectXY(
                        SkRect::MakeLTRB(22.0F, y, 478.0F, y + 60.0F), 18.0F, 18.0F);
                    fill_paint.setColor(playing
                        ? rgba_color(245, 158, 11, 0.12F)
                        : rgba_color(255, 255, 255, 0.03F));
                    canvas->drawRRect(row_box, fill_paint);
                    if (playing) {
                        border_paint.setColor(rgba_color(245, 158, 11, 0.35F));
                        canvas->drawRRect(row_box, border_paint);
                    }
                    detail::draw_hud_text_in_rect(
                        canvas, p.font_resolver, p.font_families,
                        marker, 20.0F,
                        SkRect::MakeLTRB(22.0F, y, 82.0F, y + 60.0F),
                        playing ? rgba_color(245, 158, 11) : rgba_color(100, 116, 139),
                        700, true);
                    detail::draw_hud_text_in_rect(
                        canvas, p.font_resolver, p.font_families,
                        item.title, 18.0F,
                        SkRect::MakeLTRB(84.0F, y + 8.0F, 460.0F, y + 37.0F),
                        rgba_color(248, 250, 252), 700, false);
                    detail::draw_hud_text_in_rect(
                        canvas, p.font_resolver, p.font_families,
                        item.artist, 14.0F,
                        SkRect::MakeLTRB(84.0F, y + 36.0F, 460.0F, y + 59.0F),
                        rgba_color(148, 163, 184), 400, false);
                };

                if (has_current) {
                    draw_row(p.current, 0, L"▶", true);
                }
                for (std::size_t i = 0; i < p.queue.size(); ++i) {
                    draw_row(p.queue[i], i + (has_current ? 1U : 0U),
                        L"0" + std::to_wstring(i + 1U), false);
                }
                if (p.queue.empty()) {
                    const float y = 84.0F + (has_current ? 70.0F : 0.0F);
                    detail::draw_hud_text_in_rect(
                        canvas, p.font_resolver, p.font_families,
                        L"暂无待播歌曲，扫码点歌", 16.0F,
                        SkRect::MakeLTRB(22.0F, y, 478.0F, y + 60.0F),
                        rgba_color(148, 163, 184), 400, true);
                }
            } else {
                canvas->translate(0.0F, -4.0F);
                detail::draw_hud_text_in_rect(
                    canvas, p.font_resolver, p.font_families,
                    L"扫码点歌", 32.0F,
                    SkRect::MakeLTRB(244.0F, 40.0F, 480.0F, 84.0F),
                    SK_ColorWHITE, 700, false);
                static_cast<void>(p.icons.draw(canvas, detail::HudIcon::phone, 388.0F, 48.0F, 26.0F));
                detail::draw_hud_text_in_rect(
                    canvas, p.font_resolver, p.font_families,
                    L"请确保手机和点歌设备", 14.0F,
                    SkRect::MakeLTRB(244.0F, 94.0F, 478.0F, 116.0F),
                    rgba_color(148, 163, 184), 400, false);
                detail::draw_hud_text_in_rect(
                    canvas, p.font_resolver, p.font_families,
                    L"连接在同一网络下", 14.0F,
                    SkRect::MakeLTRB(244.0F, 115.0F, 478.0F, 138.0F),
                    rgba_color(148, 163, 184), 400, false);

                if (!p.network.empty()) {
                    const SkRRect network_box = SkRRect::MakeRectXY(
                        SkRect::MakeLTRB(244.0F, 149.0F, 478.0F, 211.0F), 18.0F, 18.0F);
                    fill_paint.setColor(rgba_color(255, 255, 255, 0.04F));
                    canvas->drawRRect(network_box, fill_paint);
                    border_paint.setColor(rgba_color(255, 255, 255, 0.12F));
                    canvas->drawRRect(network_box, border_paint);
                    static_cast<void>(p.icons.draw(
                        canvas,
                        p.network_wifi ? detail::HudIcon::wifi : detail::HudIcon::ethernet,
                        258.0F, 169.0F, 22.0F));
                    detail::draw_hud_text_in_rect(
                        canvas, p.font_resolver, p.font_families,
                        p.network_wifi ? L"当前网络 (Wi-Fi)" : L"当前网络 (有线)", 11.0F,
                        SkRect::MakeLTRB(291.0F, 158.0F, 464.0F, 176.0F),
                        rgba_color(100, 116, 139), 700, false);
                    detail::draw_hud_text_in_rect(
                        canvas, p.font_resolver, p.font_families,
                        p.network, 16.0F,
                        SkRect::MakeLTRB(291.0F, 178.0F, 464.0F, 204.0F),
                        rgba_color(248, 250, 252), 700, false);
                }
            }
        }

        if (!queue_mode) {
            const float radius = std::min(18.0F * scale,
                2.0F * module_pixels * (2.0F + std::sqrt(2.0F)));
            const SkRect bounds = SkRect::MakeXYWH(qr_left, qr_top, qr_side, qr_side);
            const SkRRect clip_rrect = SkRRect::MakeRectXY(bounds, radius, radius);
            SkAutoCanvasRestore qr_guard(canvas, true);
            canvas->clipRRect(clip_rrect, true);
            canvas->drawImageRect(
                p.qr, bounds, SkSamplingOptions(SkFilterMode::kNearest));
        }

        p.snapshot = p.surface->makeImageSnapshot();
        if (!p.snapshot) {
            p.cached = false;
            return p.frame;
        }
        ++p.draws;
        ++p.frame.revision;
        p.ready = true;
    }

    if (!queue_mode) p.image = image;

    if (queue_mode && p.ready) {
        const float track_width = std::round(456.0F * scale);
        const int pixels = static_cast<int>(
            std::round(track_width * std::clamp(presentation.progress, 0.0F, 1.0F)));
        if (pixels != p.progress_pixels) {
            auto* canvas = p.surface->getCanvas();
            const float left = std::round(22.0F * scale);
            const float top = std::round(62.0F * scale);
            const float bottom = top + std::max(1.0F, std::round(4.0F * scale));
            SkAutoCanvasRestore bar_guard(canvas, true);
            canvas->resetMatrix();

            SkPaint clear_paint;
            clear_paint.setBlendMode(SkBlendMode::kSrc);
            clear_paint.setColor(rgba_color(14, 18, 26, 0.94F));
            canvas->drawRect(SkRect::MakeLTRB(left, top, left + track_width, bottom), clear_paint);

            SkPaint track_paint;
            track_paint.setColor(rgba_color(255, 255, 255, 0.08F));
            canvas->drawRect(SkRect::MakeLTRB(left, top, left + track_width, bottom), track_paint);

            if (pixels > 0) {
                SkPaint fill_paint;
                fill_paint.setColor(rgba_color(245, 158, 11));
                canvas->drawRect(
                    SkRect::MakeLTRB(left, top, left + static_cast<float>(pixels), bottom),
                    fill_paint);
            }

            p.snapshot = p.surface->makeImageSnapshot();
            if (!p.snapshot) {
                p.cached = false;
                return p.frame;
            }
            p.progress_pixels = pixels;
            ++p.progress_draws;
            ++p.frame.revision;
        }
    }

    if (blend_queue && p.ready) {
        if (!p.begin_queue_blend(presentation.monotonic_seconds)) return p.frame;
    }
    if (p.queue_blending && (!queue_mode || desired != HudScene::queue || !presentation.transitions_enabled)) {
        if (queue_mode && !p.blend_queue(scale, 1.0F)) {
            p.cached = false;
            return p.frame;
        }
        p.queue_blending = false;
    }
    if (p.queue_blending) {
        const float fraction = static_cast<float>(std::clamp(
            (presentation.monotonic_seconds - p.queue_blend_started) / kHudFadeSeconds,
            0.0, 1.0));
        if (fraction != p.queue_blend_fraction && !p.blend_queue(scale, fraction)) {
            p.cached = false;
            return p.frame;
        }
        p.queue_blending = fraction < 1.0F;
        p.frame.animating = p.frame.animating || p.queue_blending;
    }

    p.frame.skia_image = p.snapshot.get();
    p.frame.layout_ready = p.ready && p.frame.skia_image != nullptr;
    p.frame.visible = p.frame.layout_ready && p.frame.opacity > 0.0F;
    return p.frame;
}

struct HudActionRenderer::Impl {
    struct Tile {
        sk_sp<SkImage> snapshot;
        bool attempted{};
        bool ready{};
        std::uint64_t revision{};
    };

    skia::detail::FontResolver font_resolver;
    std::vector<std::wstring> font_families;
    bool initialized{};
    detail::HudSvgIcons icons;
    std::array<Tile, kActionTiles.size()> tiles;
    HudRateLabel speed;
    std::uint32_t pixels{};
    std::uint64_t draws{};

    bool ensure_initialized(const skia::FontCollection& fonts = {}) {
        if (initialized) return true;
        initialized = font_resolver.initialize(nullptr, fonts);
        return initialized;
    }

    bool draw_tile(Tile& tile, std::size_t index) {
        auto surface = make_hud_surface(pixels, pixels);
        if (!surface) return false;
        auto* canvas = surface->getCanvas();
        if (!canvas) return false;

        canvas->clear(SK_ColorTRANSPARENT);
        const float scale = static_cast<float>(pixels) / kActionTileSide;
        canvas->scale(scale, scale);

        const SkRRect box = SkRRect::MakeRectXY(
            SkRect::MakeLTRB(1.0F, 1.0F, kActionTileSide - 1.0F, kActionTileSide - 1.0F),
            24.0F, 24.0F);
        SkPaint fill_paint;
        fill_paint.setAntiAlias(true);
        fill_paint.setStyle(SkPaint::kFill_Style);
        fill_paint.setColor(rgba_color(14, 18, 26, 0.94F));
        canvas->drawRRect(box, fill_paint);

        SkPaint border_paint;
        border_paint.setAntiAlias(true);
        border_paint.setStyle(SkPaint::kStroke_Style);
        border_paint.setStrokeWidth(1.0F);
        border_paint.setColor(rgba_color(255, 255, 255, 0.12F));
        canvas->drawRRect(box, border_paint);

        const auto& design = kActionTiles[index];
        const bool waiting = index + 1 == static_cast<std::size_t>(HudAction::buffering);
        if (waiting) {
            draw_buffering_ring([&](float x, float y, float radius, float alpha) {
                fill_paint.setColor(rgba_color(6, 182, 212, alpha));
                canvas->drawCircle(x, y, radius, fill_paint);
            });
            detail::draw_hud_text_in_rect(canvas, font_resolver, font_families,
                speed.text, 10.0F, SkRect::MakeLTRB(0, 103, kActionTileSide, 121),
                rgba_color(148, 163, 184), 500, true);
        } else if (design.icon) {
            static_cast<void>(icons.draw(canvas, *design.icon, 45.0F, 24.0F, 38.0F));
        } else {
            detail::draw_hud_text_in_rect(
                canvas, font_resolver, font_families,
                design.symbol, 52.0F,
                SkRect::MakeLTRB(0.0F, 14.0F, kActionTileSide, 72.0F),
                rgba_color(6, 182, 212), 400, true);
        }

        detail::draw_hud_text_in_rect(
            canvas, font_resolver, font_families,
            design.label, 20.0F,
            SkRect::MakeLTRB(0, 74, kActionTileSide, 106),
            rgba_color(248, 250, 252), 900, true);

        tile.snapshot = surface->makeImageSnapshot();
        if (!tile.snapshot) return false;
        tile.revision = ++draws;
        return true;
    }
};

HudActionRenderer::HudActionRenderer() : impl_(std::make_unique<Impl>()) {}
HudActionRenderer::~HudActionRenderer() = default;
HudActionRenderer::HudActionRenderer(HudActionRenderer&&) noexcept = default;
HudActionRenderer& HudActionRenderer::operator=(HudActionRenderer&&) noexcept = default;

bool HudActionRenderer::initialize(const skia::FontCollection& fonts) {
    return impl_ && impl_->ensure_initialized(fonts);
}

void HudActionRenderer::set_font_families(std::vector<std::wstring> families) {
    if (!impl_) return;
    if (impl_->font_families == families) return;
    impl_->font_families = std::move(families);
    for (auto& tile : impl_->tiles) tile = {};
}

void HudActionRenderer::reset() {
    if (!impl_) return;
    const auto families = impl_->font_families;
    const auto fonts = impl_->font_resolver.private_fonts();
    const bool was_initialized = impl_->initialized;
    impl_ = std::make_unique<Impl>();
    impl_->font_families = families;
    if (was_initialized) {
        static_cast<void>(impl_->ensure_initialized(fonts));
    }
}

std::uint64_t HudActionRenderer::rasterizations() const noexcept {
    return impl_ ? impl_->draws : 0;
}

bool HudActionRenderer::draw(void* skia_canvas, const HudFrame& frame) const {
    return draw_hud_frame(skia_canvas, frame);
}

HudFrame HudActionRenderer::render(std::uint32_t width, std::uint32_t height,
        const HudFrame& card, HudActionAppearance action) {
    const auto kind = static_cast<std::uint32_t>(action.action);
    if (!impl_ || !width || !height || kind == 0 || kind > kActionTiles.size()
            || action.opacity <= 0.0F) {
        return {};
    }
    if (!impl_->ensure_initialized()) return {};

    const float scale = hud_scale(width, height);
    if (scale <= 0.0F) return {};
    const auto pixels = static_cast<std::uint32_t>(std::ceil(kActionTileSide * scale));
    const std::uint32_t right = card.layout_ready
        ? card.x + card.width
        : width - static_cast<std::uint32_t>(std::round(kHudRight * scale));
    const std::uint32_t y = card.layout_ready
        ? card.y + card.height + static_cast<std::uint32_t>(std::round(kActionTileGap * scale))
        : static_cast<std::uint32_t>(std::round(kHudTop * scale));
    if (right > width || right < pixels || y > height || pixels > height - y) {
        return {};
    }

    auto& p = *impl_;
    if (p.pixels != pixels) {
        for (auto& tile : p.tiles) tile = {};
        p.pixels = pixels;
    }
    auto& tile = p.tiles[kind - 1U];
    if (action.action == HudAction::buffering && p.speed.update(action.bytes_per_second)) {
        tile.attempted = false;
    }
    if (!tile.attempted) {
        tile.attempted = true;
        tile.ready = p.draw_tile(tile, kind - 1U);
    }
    if (!tile.ready || !tile.snapshot) return {};

    return HudFrame{
        tile.snapshot.get(),
        right - pixels,
        y,
        pixels,
        pixels,
        tile.revision,
        true,
        action.opacity,
        action.animating,
        true,
        HudScene::hidden,
        HudScene::hidden,
    };
}

struct AnnouncementRenderer::Impl {
    skia::detail::FontResolver font_resolver;
    std::vector<std::wstring> font_families;
    bool initialized{};
    sk_sp<SkSurface> surface;
    sk_sp<SkImage> snapshot;
    sk_sp<SkShader> background_shader;
    sk_sp<SkShader> ink_shader;
    std::wstring text;
    detail::HudTextLayout layout;
    AnnouncementScroll scroll;
    HudFrame frame{.opacity = 0.0F};
    double fade_started{};
    double fade_last_now{};
    float fade_from{};
    bool fade_target{};
    float scale{};
    double measured_width{};
    float text_y{};
    std::uint64_t prepared_submission{};
    bool prepared{};
    bool blank{};
    std::uint64_t layout_count{};
    std::uint64_t draw_count{};

    bool ensure_initialized(const skia::FontCollection& fonts = {}) {
        if (initialized) return true;
        initialized = font_resolver.initialize(nullptr, fonts);
        return initialized;
    }

    void update_opacity(bool show, double now) noexcept {
        if (now < fade_last_now) {
            fade_from = frame.opacity;
            fade_started = now;
        }
        const double elapsed = std::max(0.0, now - fade_started);
        const float fraction = elapsed + 1e-9 >= kHudFadeSeconds
            ? 1.0F
            : static_cast<float>(elapsed / kHudFadeSeconds);
        frame.opacity = fade_from + ((fade_target ? 1.0F : 0.0F) - fade_from) * fraction;
        if (show != fade_target) {
            fade_from = frame.opacity;
            fade_target = show;
            fade_started = now;
        }
        fade_last_now = now;
    }

    bool measure(const std::wstring& value) {
        if (!layout.glyphs.empty() && text == value) return true;
        if (!ensure_initialized()) return false;
        auto next = detail::layout_hud_text(
            font_resolver, font_families, value, 26.0F, 500, 0.52F, -1.0F);
        if (next.glyphs.empty()) return false;
        measured_width = next.width;
        text_y = (72.0F - next.height) * 0.5F;
        text = value;
        layout = std::move(next);
        ++layout_count;
        return true;
    }

    bool ensure_target(std::uint32_t w, std::uint32_t h, float s) {
        if (surface && static_cast<std::uint32_t>(surface->width()) == w
                && static_cast<std::uint32_t>(surface->height()) == h
                && scale == s) {
            return true;
        }
        background_shader.reset();
        ink_shader.reset();
        snapshot.reset();
        surface = make_hud_surface(w, h);
        if (!surface) return false;

        const float logical_width = static_cast<float>(w) / s;
        const std::array<SkPoint, 2> bg_pts{SkPoint{0.0F, 0.0F}, SkPoint{0.0F, 72.0F}};
        const std::array<SkColor, 2> bg_colors{
            rgba_color(14, 18, 26, 0.70F),
            rgba_color(14, 18, 26, 0.54F),
        };
        const std::array<SkScalar, 2> bg_stops{0.0F, 1.0F};
        background_shader = skia::detail::make_linear_gradient(bg_pts, bg_colors, bg_stops);

        const std::array<SkPoint, 2> ink_pts{SkPoint{0.0F, 0.0F}, SkPoint{logical_width, 0.0F}};
        const std::array<SkColor, 6> ink_colors{
            rgba_color(226, 232, 240, 0.0F),
            rgba_color(226, 232, 240, 0.0F),
            rgba_color(226, 232, 240, 1.0F),
            rgba_color(226, 232, 240, 1.0F),
            rgba_color(226, 232, 240, 0.0F),
            rgba_color(226, 232, 240, 0.0F),
        };
        const std::array<SkScalar, 6> ink_stops{
            0.0F,
            24.0F / logical_width,
            112.0F / logical_width,
            std::max(112.0F, logical_width - 156.0F) / logical_width,
            (logical_width - 24.0F) / logical_width,
            1.0F,
        };
        ink_shader = skia::detail::make_linear_gradient(ink_pts, ink_colors, ink_stops);
        if (!background_shader || !ink_shader) return false;

        scale = s;
        scroll.hide();
        return true;
    }
};

AnnouncementRenderer::AnnouncementRenderer() : impl_(std::make_unique<Impl>()) {}
AnnouncementRenderer::~AnnouncementRenderer() = default;
AnnouncementRenderer::AnnouncementRenderer(AnnouncementRenderer&&) noexcept = default;
AnnouncementRenderer& AnnouncementRenderer::operator=(AnnouncementRenderer&&) noexcept = default;

bool AnnouncementRenderer::initialize(const skia::FontCollection& fonts) {
    return impl_ && impl_->ensure_initialized(fonts);
}

void AnnouncementRenderer::set_font_families(std::vector<std::wstring> families) {
    if (!impl_) return;
    if (impl_->font_families == families) return;
    impl_->font_families = std::move(families);
    impl_->layout = {};
    impl_->text.clear();
    impl_->prepared = false;
}

void AnnouncementRenderer::reset() {
    if (!impl_) return;
    const auto families = impl_->font_families;
    const auto fonts = impl_->font_resolver.private_fonts();
    const bool was_initialized = impl_->initialized;
    impl_ = std::make_unique<Impl>();
    impl_->font_families = families;
    if (was_initialized) {
        static_cast<void>(impl_->ensure_initialized(fonts));
    }
}

void AnnouncementRenderer::hide() noexcept {
    if (!impl_) return;
    auto& p = *impl_;
    p.scroll.hide();
    p.frame.visible = false;
    p.frame.animating = false;
    p.frame.layout_ready = false;
    p.frame.opacity = 0.0F;
    p.fade_from = 0.0F;
    p.fade_target = false;
    p.fade_started = 0.0;
    p.fade_last_now = 0.0;
}

std::uint64_t AnnouncementRenderer::layouts() const noexcept {
    return impl_ ? impl_->layout_count : 0;
}

std::uint64_t AnnouncementRenderer::rasterizations() const noexcept {
    return impl_ ? impl_->draw_count : 0;
}

double AnnouncementRenderer::text_width() const noexcept {
    return impl_ ? impl_->measured_width : 0.0;
}

bool AnnouncementRenderer::visible() const noexcept {
    return impl_ && impl_->frame.visible;
}

bool AnnouncementRenderer::draw(void* skia_canvas) const {
    return impl_ && draw_hud_frame(skia_canvas, impl_->frame);
}

const HudFrame& AnnouncementRenderer::render(std::uint32_t width, std::uint32_t height,
        const AnnouncementText* value, bool enabled,
        const HudFrame& card, double now) {
    auto& p = *impl_;
    if (!width || !height || !std::isfinite(now)) {
        hide();
        return p.frame;
    }

    const bool requested = enabled && value && value->visible && !value->text.empty()
        && value->text.size() <= kAnnouncementMaxTextUnits
        && card.scene != HudScene::queue && card.target_scene != HudScene::queue;

    if (requested && (!p.prepared || p.prepared_submission != value->submission)) {
        p.blank = std::all_of(value->text.begin(), value->text.end(),
            [](wchar_t c) { return std::iswspace(c) != 0; });
        if (!p.blank && !p.measure(value->text)) {
            hide();
            return p.frame;
        }
        p.prepared_submission = value->submission;
        p.prepared = true;
    }

    if (!requested || p.blank) {
        if (static_cast<std::uint64_t>(p.frame.x) + p.frame.width > width
                || static_cast<std::uint64_t>(p.frame.y) + p.frame.height > height) {
            hide();
            return p.frame;
        }
        p.update_opacity(false, now);
        p.scroll.hide();
        p.frame.visible = p.frame.layout_ready && p.frame.opacity > 0.0F;
        p.frame.animating = p.frame.visible;
        if (!p.frame.visible) p.frame.layout_ready = false;
        return p.frame;
    }

    const float scale = hud_scale(width, height);
    const auto left = static_cast<std::uint32_t>(std::round(50.0F * scale));
    const std::uint32_t right = card.layout_ready && card.scene == HudScene::qr
        ? card.x - std::min(card.x, static_cast<std::uint32_t>(std::round(40.0F * scale)))
        : width - std::min(width, left);
    if (right <= left || scale <= 0.0F
            || static_cast<float>(right - left) / scale < 272.0F) {
        hide();
        return p.frame;
    }

    const auto strip_w = right - left;
    const auto strip_h = static_cast<std::uint32_t>(std::ceil(72.0F * scale));
    if (!p.ensure_target(strip_w, strip_h, scale)) {
        hide();
        return p.frame;
    }

    const float logical_width = static_cast<float>(strip_w) / scale;
    const auto position = p.scroll.sample(
        value->submission, logical_width, p.measured_width, now);
    if (!position.valid) {
        hide();
        return p.frame;
    }

    auto* canvas = p.surface->getCanvas();
    if (!canvas) {
        hide();
        return p.frame;
    }

    canvas->resetMatrix();
    canvas->clear(SK_ColorTRANSPARENT);
    canvas->scale(scale, scale);

    const SkRRect rect = SkRRect::MakeRectXY(
        SkRect::MakeLTRB(0.5F, 0.5F, logical_width - 0.5F, 71.5F), 18.0F, 18.0F);
    SkPaint bg_paint;
    bg_paint.setAntiAlias(true);
    bg_paint.setStyle(SkPaint::kFill_Style);
    bg_paint.setShader(p.background_shader);
    canvas->drawRRect(rect, bg_paint);

    SkPaint border_paint;
    border_paint.setAntiAlias(true);
    border_paint.setStyle(SkPaint::kStroke_Style);
    border_paint.setStrokeWidth(1.0F);
    border_paint.setColor(rgba_color(255, 255, 255, 0.12F));
    canvas->drawRRect(rect, border_paint);

    {
        SkAutoCanvasRestore clip_guard(canvas, true);
        canvas->clipRect(SkRect::MakeLTRB(0.0F, 0.0F, logical_width, 72.0F), false);
        if (position.x < logical_width && position.x + p.measured_width > 0.0) {
            SkPaint text_paint;
            text_paint.setAntiAlias(true);
            text_paint.setShader(p.ink_shader);
            detail::draw_hud_text_layout(
                canvas, p.layout, static_cast<float>(position.x), p.text_y, text_paint);
        }
    }

    p.snapshot = p.surface->makeImageSnapshot();
    if (!p.snapshot) {
        hide();
        return p.frame;
    }

    p.frame.skia_image = p.snapshot.get();
    p.frame.x = left;
    p.frame.y = static_cast<std::uint32_t>(std::round(40.0F * scale));
    p.frame.width = strip_w;
    p.frame.height = static_cast<std::uint32_t>(p.surface->height());
    p.frame.revision = ++p.draw_count;
    p.update_opacity(true, now);
    p.frame.visible = p.frame.opacity > 0.0F;
    p.frame.layout_ready = true;
    p.frame.animating = true;
    return p.frame;
}

}
