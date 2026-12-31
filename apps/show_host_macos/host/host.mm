#include "../stage/audience.hpp"
#include "../cast/cast.hpp"
#include "../media/media.hpp"
#include "../stage/stage.hpp"
#include "../../show_host_shared/playback.hpp"

#import <CoreImage/CoreImage.h>
#import <Foundation/Foundation.h>
#import <Network/Network.h>
#import <QuartzCore/QuartzCore.h>

#include <atomic>
#include <mutex>
#include <unordered_map>

namespace {

using namespace kirakara::show;
using namespace kirakara::show::macos;
using Text = const char16_t*;
using LanCallback = void (*)(void*, uint64_t, bool);

constexpr uint32_t kFrameWidth = 1920;
constexpr uint32_t kFrameHeight = 1080;

struct QueueItem {
    Text title, artist;
};

struct HudInput {
    uint32_t size, abi, flags, count;
    uint64_t revision;
    Text network;
    const QueueItem* queue;
    Text title, artist;
};

struct QrInput {
    uint32_t size, abi;
    uint64_t revision;
    uint32_t pixels, modules;
    const uint8_t* png;
    uint32_t length, reserved;
};

struct Asset {
    uint32_t size, reserved;
    uint64_t revision;
    Text key, path;
};

struct Overlay {
    uint32_t size, flags;
    uint64_t revision;
    Text payload;
    Asset qr;
    Text announcement;
    Asset decoration;
};

NSString* string_value(Text value) {
    if (!value) return @"";
    return [[NSString alloc] initWithCharacters:reinterpret_cast<const unichar*>(value)
        length:std::char_traits<char16_t>::length(value)];
}

std::string utf8(Text value) {
    const char* text = string_value(value).UTF8String;
    return text ? text : "";
}

std::wstring hud_text(Text value) {
    NSData* data = [string_value(value) dataUsingEncoding:NSUTF32LittleEndianStringEncoding];
    std::wstring text(data.length / sizeof(wchar_t), L'\0');
    if (data.length) [data getBytes:text.data() length:data.length];
    return text;
}

struct Buffer {
    CVPixelBufferRef pixels{};
    Buffer() = default;
    Buffer(const Buffer&) = delete;
    Buffer& operator=(const Buffer&) = delete;
    ~Buffer() { reset(); }
    void reset(CVPixelBufferRef next = nullptr) {
        if (pixels) CVPixelBufferRelease(pixels);
        pixels = next;
    }
};

struct Prepared {
    explicit Prepared(const skia::FontCollection& fonts) : stage(std::make_shared<Stage>(fonts)) {}
    host::Program source;
    std::shared_ptr<Media> media = std::make_shared<Media>();
    std::shared_ptr<Stage> stage;

    bool load() {
        return stage->load(source.lyric) &&
            media->load(source.video, source.vocal, source.accompaniment, source.clock_mode);
    }
};

struct Host {
    explicit Host(skia::FontCollection collection) : fonts(std::move(collection)) {}
    const skia::FontCollection fonts;
    std::mutex mutex;
    std::mutex render_mutex;
    host::Playback<Media> playback;
    std::shared_ptr<Prepared> standby;
    uint64_t prepare_id{};
    std::shared_ptr<Stage> idle = std::make_shared<Stage>(fonts);
    std::shared_ptr<Stage> stage = idle;
    std::unique_ptr<Audience> audience;
    std::unique_ptr<Cast> cast;
#ifdef KIRAKARA_BUILD_IOS_HOST
    bool airplay_active{};
#endif
    Buffer video, background;
    host::HudState hud;
    host::HudActionEvent action;
    host::AnnouncementText announcement;
    nw_path_monitor_t monitor{};
    dispatch_queue_t lan_queue = dispatch_queue_create("com.kirakara.host.lan", DISPATCH_QUEUE_SERIAL);
    bool monitor_started{};
    LanCallback callback{};
    void* context{};
    uint64_t network_revision{};
    bool lan_available{true};
    bool hold_previous{};
    bool closed{};

    void set_lan_callback(LanCallback next, void* next_context) {
        auto update = ^{
            std::lock_guard lock(mutex);
            if (closed && next) return;
            callback = next;
            context = next_context;
            if (next && !monitor_started) {
                monitor_started = true;
                nw_path_monitor_start(monitor);
            }
        };
        if (dispatch_get_specific(this)) {
            update();
        } else {
            dispatch_sync(lan_queue, update);
        }
    }

    std::unique_ptr<Cast> take_cast() {
#ifdef KIRAKARA_BUILD_IOS_HOST
        airplay_active = false;
#endif
        if (cast && playback.media) playback.media->set_casting(false);
        return std::move(cast);
    }

    bool load(const host::Program& program, bool seamless) {
        std::shared_ptr<Prepared> next;
        uint64_t id;
        {
            std::lock_guard lock(mutex);
            if (closed) return false;
            id = ++playback.generation;
            ++prepare_id;
            if (standby && standby->source == program) next = std::move(standby);
            standby.reset();
        }
        if (!next) {
            next = std::make_shared<Prepared>(fonts);
            next->source = program;
            if (!next->load()) return false;
        }
        std::lock_guard lock(mutex);
        if (closed || id != playback.generation) return false;
        hold_previous = seamless && video.pixels && next->media->width() > 0;
        video.reset();
        playback.replace(next->media);
        if (cast && cast->port()) {
            playback.media->set_casting(true);
#ifdef KIRAKARA_BUILD_IOS_HOST
            if (airplay_active) playback.media->set_airplay_active(true);
#endif
        }
        stage = std::move(next->stage);
        return true;
    }

#ifdef KIRAKARA_BUILD_IOS_HOST
    CVPixelBufferRef render(bool audience_frame, CVPixelBufferRef previous = nullptr) {
#else
    CVPixelBufferRef render(bool audience_frame) {
#endif
        @autoreleasepool {
            std::lock_guard drawing(render_mutex);
            std::unique_lock lock(mutex);
            if (closed) return nullptr;
            auto renderer = stage;
            auto media = playback.media;
            const auto state = playback.current_state();
            const double position = media ? media->position() : 0.0;
            if (media) {
                if (auto pixels = media->copy_frame()) {
                    video.reset(pixels);
                    hold_previous = false;
                }
                if (hold_previous && position < 1.0) {
#ifdef KIRAKARA_BUILD_IOS_HOST
                    if (previous && !media->failed()) return CVPixelBufferRetain(previous);
#endif
                    return nullptr;
                }
            }
            Frame frame;
            Buffer source;
            source.reset(CVPixelBufferRetain(media ? video.pixels : background.pixels));
            frame.video = source.pixels;
            frame.width = kFrameWidth;
            frame.height = kFrameHeight;
            frame.time = std::max(0.0, position + playback.offset);
            frame.audience = audience_frame;
            frame.static_program = state != host::State::playing;
            if (audience_frame) {
                frame.hud = hud;
                if (!lan_available || (frame.hud.qr && frame.hud.qr->network_revision != network_revision)) {
                    frame.hud.qr.reset();
                }
                frame.announcement = announcement;
                frame.action = action;
                frame.clock = {playback.instance, playback.discontinuity, position,
                    media ? media->duration() : 0.0, CACurrentMediaTime(),
                    bool(media), state == host::State::playing && !media->buffering(),
                    bool(media), false};
            }
            const auto revision = playback.discontinuity;
            lock.unlock();
            auto pixels = renderer->render(frame);
            lock.lock();
            if (closed || stage != renderer || revision != playback.discontinuity) {
                if (pixels) CVPixelBufferRelease(pixels);
                return nullptr;
            }
            return pixels;
        }
    }
};

std::mutex registry_mutex;
std::unordered_map<void*, std::shared_ptr<Host>> registry;
uintptr_t next_id{};

std::shared_ptr<Host> lookup(void* handle) {
    std::lock_guard lock(registry_mutex);
    auto it = registry.find(handle);
    return it == registry.end() ? nullptr : it->second;
}

template<class Fn>
auto access_host(void* handle, Fn operation) {
    using Result = decltype(operation(std::declval<Host&>()));
    auto h = lookup(handle);
    if (!h) return Result();
    @autoreleasepool {
        std::lock_guard lock(h->mutex);
        if (h->closed) return Result();
        return operation(*h);
    }
}

}

extern "C" {

void* show_host_create_with_font_directory(Text directory) {
    auto h = std::make_shared<Host>(skia::load_font_directory(utf8(directory)));
    std::weak_ptr<Host> weak = h;
    h->audience = std::make_unique<Audience>([weak]() -> CVPixelBufferRef {
        auto host = weak.lock();
        return host ? host->render(true) : nullptr;
    });
    h->monitor = nw_path_monitor_create();
    dispatch_queue_set_specific(h->lan_queue, h.get(), h.get(), nullptr);
    nw_path_monitor_set_queue(h->monitor, h->lan_queue);
    nw_path_monitor_set_update_handler(h->monitor, ^(nw_path_t path) {
        auto host = weak.lock();
        if (!host) return;
        LanCallback callback;
        void* context;
        uint64_t revision;
        const bool available = nw_path_get_status(path) == nw_path_status_satisfied;
        {
            std::lock_guard lock(host->mutex);
            if (host->closed || !host->callback) return;
            callback = host->callback;
            context = host->context;
            revision = ++host->network_revision;
            host->lan_available = available;
        }
        callback(context, revision, available);
    });
    std::lock_guard lock(registry_mutex);
    void* handle = reinterpret_cast<void*>(++next_id);
    registry.emplace(handle, std::move(h));
    return handle;
}

void* show_host_create() {
    return show_host_create_with_font_directory(nullptr);
}

void show_host_destroy(void* handle) {
    std::shared_ptr<Host> h;
    {
        std::lock_guard lock(registry_mutex);
        auto node = registry.extract(handle);
        if (!node) return;
        h = std::move(node.mapped());
    }
    std::unique_ptr<Cast> cast;
    {
        std::lock_guard lock(h->mutex);
        h->closed = true;
        cast = std::move(h->cast);
        h->audience->set_visible(false);
        h->playback.stop();
    }
    h->set_lan_callback(nullptr, nullptr);
    if (h->monitor_started) nw_path_monitor_cancel(h->monitor);
}

bool show_host_start_cast_stream(void* handle, uint16_t port) {
    auto host = lookup(handle);
    if (!host) return false;
    std::weak_ptr<Host> weak = host;
#ifdef KIRAKARA_BUILD_IOS_HOST
    auto render = [weak](CVPixelBufferRef previous) -> CVPixelBufferRef {
        auto current = weak.lock();
        return current ? current->render(true, previous) : nullptr;
    };
#else
    auto render = [weak]() -> CVPixelBufferRef {
        auto current = weak.lock();
        return current ? current->render(true) : nullptr;
    };
#endif
    auto audio = [weak](float* samples, unsigned frames) {
        if (auto current = weak.lock()) {
            std::lock_guard lock(current->mutex);
            if (auto media = current->playback.media) media->read_cast_audio(samples, frames);
        }
    };
    auto on_failure = [handle] {
        dispatch_async(dispatch_get_global_queue(QOS_CLASS_UTILITY, 0), ^{
            access_host(handle, [](Host& h) {
                if (h.cast && !h.cast->port()) return h.take_cast();
                return std::unique_ptr<Cast>{};
            });
        });
    };
    std::unique_ptr<Cast> expired;
    std::lock_guard lock(host->mutex);
    if (host->closed) return false;
    if (host->cast) {
        const auto active_port = host->cast->port();
        if (active_port) return !port || active_port == port;
        expired = host->take_cast();
    }
    auto cast = std::make_unique<Cast>();
    if (!cast->start(port, std::move(render), std::move(audio), on_failure)) return false;
    host->cast = std::move(cast);
    if (host->playback.media) host->playback.media->set_casting(true);
    return true;
}

uint16_t show_host_get_cast_stream_port(void* handle) {
    return access_host(handle, [](Host& h) -> uint16_t { return h.cast ? h.cast->port() : 0; });
}

void show_host_stop_cast_stream(void* handle) {
    access_host(handle, [](Host& h) { return h.take_cast(); });
}

#ifdef KIRAKARA_BUILD_IOS_HOST
bool show_host_set_airplay_active(void* handle, uint16_t port, bool active) {
    return access_host(handle, [port, active](Host& h) {
        if (!port || !h.cast || h.cast->port() != port) return false;
        h.airplay_active = active;
        if (h.playback.media) h.playback.media->set_airplay_active(active);
        return true;
    });
}
#endif

bool show_host_load_with_options(void* handle, Text video, Text lyric, Text vocal,
        Text accompaniment, int clock, int transition) {
    @autoreleasepool {
        auto h = lookup(handle);
        return h && h->load({utf8(video), utf8(lyric), utf8(vocal), utf8(accompaniment), clock},
                            transition == 1);
    }
}

bool show_host_load_with_clock(void* handle, Text video, Text lyric, Text vocal,
        Text accompaniment, int clock) {
    return show_host_load_with_options(handle, video, lyric, vocal, accompaniment, clock, 0);
}

bool show_host_load(void* handle, Text video, Text lyric, Text vocal, Text accompaniment) {
    return show_host_load_with_clock(handle, video, lyric, vocal, accompaniment, 0);
}

bool show_host_prepare_next(void* handle, Text video, Text lyric, Text vocal,
        Text accompaniment, int clock) {
    auto h = lookup(handle);
    if (!h) return false;
    auto next = std::make_shared<Prepared>(h->fonts);
    next->source = {utf8(video), utf8(lyric), utf8(vocal), utf8(accompaniment), clock};
    std::lock_guard lock(h->mutex);
    if (h->closed) return false;
    const auto request = ++h->prepare_id;
    h->standby.reset();
    std::weak_ptr<Host> weak = h;
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_UTILITY, 0), ^{
        @autoreleasepool {
            if (!next->load()) return;
            if (auto host = weak.lock()) {
                std::lock_guard guard(host->mutex);
                if (!host->closed && request == host->prepare_id) host->standby = next;
            }
        }
    });
    return true;
}

void show_host_play(void* handle) {
    access_host(handle, [](Host& h) { h.playback.play(); });
}

void show_host_pause(void* handle) {
    access_host(handle, [](Host& h) { h.playback.pause(); });
}

void show_host_stop(void* handle) {
    access_host(handle, [](Host& h) {
        ++h.prepare_id;
        h.standby.reset();
        h.playback.stop();
        h.video.reset();
        h.stage = h.idle;
        h.hold_previous = false;
    });
}

void show_host_seek(void* handle, double seconds) {
    access_host(handle, [seconds](Host& h) { h.playback.seek(seconds); });
}

void show_host_replay(void* handle) {
    access_host(handle, [](Host& h) { h.playback.replay(); });
}

void show_host_set_volume(void* handle, int volume) {
    access_host(handle, [volume](Host& h) { h.playback.set_volume(volume); });
}

void show_host_set_key_semitones(void* handle, int key) {
    access_host(handle, [key](Host& h) { h.playback.set_key(key); });
}

void show_host_set_audio_clock_offset(void* handle, double seconds) {
    access_host(handle, [seconds](Host& h) { h.playback.set_offset(seconds); });
}

bool show_host_set_audio_track(void* handle, int index) {
    return access_host(handle, [index](Host& h) {
        return h.playback.media && (index == 0 || index == 1) && h.playback.media->set_track(index);
    });
}

double show_host_get_position(void* handle) {
    return access_host(handle, [](Host& h) {
        return h.playback.media ? h.playback.media->position() : 0.0;
    });
}

double show_host_get_duration(void* handle) {
    return access_host(handle, [](Host& h) {
        return h.playback.media ? h.playback.media->duration() : 0.0;
    });
}

int show_host_get_state(void* handle) {
    return access_host(handle, [](Host& h) { return int(h.playback.current_state()); });
}

bool show_host_is_buffering(void* handle) {
    return access_host(handle, [](Host& h) {
        return h.playback.media && h.playback.media->buffering();
    });
}

#if defined(kirakara_host_EXPORTS)
bool show_host_playback_failed(void* handle) {
    return access_host(handle, [](Host& h) {
        const auto& media = h.playback.media;
        return media && media->failed();
    });
}
#endif

uint32_t show_host_get_width(void* handle) { return lookup(handle) ? kFrameWidth : 0; }
uint32_t show_host_get_height(void* handle) { return lookup(handle) ? kFrameHeight : 0; }

CVPixelBufferRef show_host_copy_preview(void* handle) {
    auto host = lookup(handle);
    return host ? host->render(false) : nullptr;
}

void show_host_set_stage_visible(void* handle, bool visible) {
    access_host(handle, [visible](Host& h) { h.audience->set_visible(visible); });
}

void show_host_set_stage_window_rect(void* handle, int x, int y, unsigned w, unsigned height) {
    access_host(handle, [=](Host& h) { h.audience->set_rect(x, y, w, height); });
}

void show_host_set_lan_state_callback(void* handle, LanCallback callback, void* context) {
    if (auto host = lookup(handle)) host->set_lan_callback(callback, context);
}

bool show_host_set_audience_hud_state(void* handle, const HudInput* input) {
    if (!input || input->size < sizeof(HudInput) || input->abi != host::kHudAbiVersion ||
            input->count > host::kHudMaxQueueItems || (input->count && !input->queue)) return false;
    return access_host(handle, [input](Host& h) {
        host::HudState next;
        next.revision = input->revision;
        next.options = {bool(input->flags & 1), bool(input->flags & 2), bool(input->flags & 4)};
        next.network_wifi = input->flags & 8;
        next.network_name = hud_text(input->network);
        next.current = {hud_text(input->title), hud_text(input->artist)};
        next.qr = h.hud.qr;
        for (uint32_t i = 0; i < input->count; ++i) {
            const auto& item = input->queue[i];
            next.queue.push_back({hud_text(item.title), hud_text(item.artist)});
        }
        if (!next.valid()) return false;
        h.hud = std::move(next);
        return true;
    });
}

bool show_host_set_phone_order_qr_image(void* handle, const QrInput* input) {
    return access_host(handle, [input](Host& h) {
        if (!input) {
            h.hud.qr.reset();
            return true;
        }
        if (input->size < sizeof(QrInput) || input->abi != host::kHudAbiVersion ||
                !input->png || input->length > host::kHudMaxQrBytes) return false;
        auto image = std::make_shared<host::HudQrImage>();
        image->revision = input->revision;
        image->network_revision = h.network_revision;
        image->pixel_size = input->pixels;
        image->modules = input->modules;
        image->png.assign(input->png, input->png + input->length);
        if (!image->valid()) return false;
        h.hud.qr = std::move(image);
        return true;
    });
}

bool show_host_set_stage_overlay_state(void* handle, const Overlay* input) {
    if (!input || input->size < sizeof(Overlay)) return false;
    return access_host(handle, [input](Host& h) {
        auto text = hud_text(input->announcement);
        if (text.size() > host::kAnnouncementMaxTextUnits) return false;
        h.announcement = {input->revision, bool(input->flags & 2), std::move(text)};
        return true;
    });
}

bool show_host_notify_playback_action(void* handle, uint32_t code, uint64_t sequence) {
    if (!sequence || code > uint32_t(host::HudAction::pitch_down)) return false;
    return access_host(handle, [=](Host& h) {
        h.action.notify(host::HudAction(code), sequence, CACurrentMediaTime());
        return true;
    });
}

bool show_host_set_buffering_hud(void* handle, bool visible, uint64_t bytes_per_second) {
    return access_host(handle, [=](Host& h) {
        h.action.set_buffering(visible, bytes_per_second, CACurrentMediaTime());
        return true;
    });
}

bool show_host_set_idle_background_image(void* handle, Text path) {
    return access_host(handle, [path](Host& h) {
        if (!path || !*path) {
            h.background.reset();
            return true;
        }
        CIImage* image = [CIImage imageWithContentsOfURL:[NSURL fileURLWithPath:string_value(path)]];
        if (!image || CGRectIsEmpty(image.extent)) return false;
        CVPixelBufferRef pixels = nullptr;
        NSDictionary* attrs = @{(id)kCVPixelBufferIOSurfacePropertiesKey: @{},
                                (id)kCVPixelBufferMetalCompatibilityKey: @YES};
        if (CVPixelBufferCreate(nullptr, image.extent.size.width, image.extent.size.height,
                kCVPixelFormatType_32BGRA, (__bridge CFDictionaryRef)attrs, &pixels) != kCVReturnSuccess)
            return false;
        [[CIContext contextWithOptions:@{kCIContextUseSoftwareRenderer: @YES}] render:image toCVPixelBuffer:pixels];
        h.background.reset(pixels);
        return true;
    });
}

}
