#include "session.hpp"
#include <include/core/SkString.h>

namespace kirakara::show::android {
namespace {

using Text = const char16_t*;
using Handle = void*;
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
static_assert(sizeof(HudInput) == 56 && sizeof(QrInput) == 40 && sizeof(Overlay) == 96);
static_assert(sizeof(bool) == 1 && sizeof(int) == 4 && sizeof(Handle) == 8);

std::shared_ptr<Session> session(Handle handle) {
    return std::dynamic_pointer_cast<Session>(find(reinterpret_cast<intptr_t>(handle)));
}

template<class Emit> void decode(Text text, Emit emit) {
    while (text && *text) {
        uint32_t code = *text++;
        if (code >= 0xd800 && code < 0xdc00 && *text >= 0xdc00 && *text < 0xe000) {
            code = 0x10000 + ((code - 0xd800) << 10) + (*text++ - 0xdc00);
        } else if (code >= 0xd800 && code < 0xe000) code = 0xfffd;
        emit(code);
    }
}

std::wstring wide(Text text) {
    std::wstring result;
    decode(text, [&](uint32_t code) { result.push_back(static_cast<wchar_t>(code)); });
    return result;
}

std::string utf8(Text text) {
    SkString result;
    decode(text, [&](uint32_t code) { result.appendUnichar(code); });
    return {result.c_str(), result.size()};
}

} // namespace

HOST_API Handle show_host_create_with_font_directory(Text directory) {
    if (!jvm) return nullptr;
    auto fonts = skia::load_font_directory(utf8(directory));
    return reinterpret_cast<Handle>(publish(std::make_shared<Session>(std::move(fonts))));
}

HOST_API Handle show_host_create() {
    return show_host_create_with_font_directory(nullptr);
}

HOST_API void show_host_destroy(Handle handle) {
    auto entry = std::dynamic_pointer_cast<Session>(withdraw(reinterpret_cast<intptr_t>(handle)));
    if (entry) entry->close();
}

HOST_API void Java_moe_kirakara_app_NativeStage_retire(JNIEnv*, jobject, jlong id) {
    show_host_destroy(reinterpret_cast<Handle>(id));
}

HOST_API bool show_host_set_audience_hud_state(Handle handle, const HudInput* input) {
    auto sessionPtr = session(handle);
    if (!sessionPtr || !input || input->size < sizeof(HudInput) || input->abi != host::kHudAbiVersion ||
        input->count > host::kHudMaxQueueItems || (input->count && !input->queue)) return false;
    host::HudState state;
    state.revision = input->revision;
    state.options = {bool(input->flags & 1), bool(input->flags & 2), bool(input->flags & 4)};
    state.network_wifi = input->flags & 8;
    state.network_name = wide(input->network);
    state.current = {wide(input->title), wide(input->artist)};
    for (uint32_t i = 0; i < input->count; ++i)
        state.queue.push_back({wide(input->queue[i].title), wide(input->queue[i].artist)});
    if (!state.valid()) return false;
    sessionPtr->hud([state = std::move(state)](Audience& target) mutable {
        state.qr = std::move(target.hud.qr);
        target.hud = std::move(state);
    });
    return true;
}

HOST_API bool show_host_set_phone_order_qr_image(Handle handle, const QrInput* input) {
    auto sessionPtr = session(handle);
    if (!sessionPtr) return false;
    std::shared_ptr<host::HudQrImage> image;
    if (input) {
        if (input->size < sizeof(QrInput) || input->abi != host::kHudAbiVersion ||
                !input->png || input->length > host::kHudMaxQrBytes) return false;
        image = std::make_shared<host::HudQrImage>();
        image->revision = image->network_revision = input->revision;
        image->pixel_size = input->pixels;
        image->modules = input->modules;
        image->png.assign(input->png, input->png + input->length);
        if (!image->valid()) return false;
    }
    sessionPtr->hud([image](Audience& target) { target.hud.qr = image; });
    return true;
}

HOST_API bool show_host_set_stage_overlay_state(Handle handle, const Overlay* input) {
    auto sessionPtr = session(handle);
    if (!sessionPtr || !input || input->size < sizeof(Overlay)) return false;
    host::AnnouncementText ticker{input->revision, bool(input->flags & 2), wide(input->announcement)};
    if (ticker.text.size() > host::kAnnouncementMaxTextUnits) return false;
    sessionPtr->hud([text = std::move(ticker)](Audience& target) mutable { target.ticker = std::move(text); });
    return true;
}

HOST_API bool show_host_notify_playback_action(Handle handle, uint32_t code, uint64_t sequence) {
    auto sessionPtr = session(handle);
    if (!sessionPtr || !sequence || code > uint32_t(host::HudAction::pitch_down)) return false;
    const auto action = static_cast<host::HudAction>(code);
    sessionPtr->hud([=](Audience& target) {
        target.action.notify(action, sequence, Audience::seconds());
    });
    return true;
}

HOST_API bool show_host_set_buffering_hud(Handle handle, bool visible, uint64_t bytes_per_second) {
    auto sessionPtr = session(handle);
    if (!sessionPtr) return false;
    sessionPtr->hud([=](Audience& target) {
        target.action.set_buffering(visible, bytes_per_second, Audience::seconds());
    });
    return true;
}

HOST_API bool show_host_start_cast_stream(Handle handle, uint16_t port) {
    auto host = session(handle);
    return host && host->startCast(port);
}
HOST_API uint16_t show_host_get_cast_stream_port(Handle handle) {
    auto host = session(handle);
    return host ? host->castPort.load() : 0;
}
HOST_API void show_host_stop_cast_stream(Handle handle) {
    if (auto host = session(handle)) host->stopCast();
}

HOST_API bool show_host_load_with_options(Handle handle, Text video, Text lyric,
        Text vocal, Text accompaniment, int clock, int transition) {
    auto host = session(handle);
    return host && host->load({utf8(video), utf8(lyric), utf8(vocal), utf8(accompaniment), clock},
        transition == 1);
}

HOST_API bool show_host_prepare_next(Handle handle, Text video, Text lyric,
        Text vocal, Text accompaniment, int clock) {
    auto host = session(handle);
    return host && host->prepare({utf8(video), utf8(lyric), utf8(vocal), utf8(accompaniment), clock});
}

HOST_API bool show_host_load_with_clock(Handle handle, Text video, Text lyric,
        Text vocal, Text accompaniment, int clock) {
    return show_host_load_with_options(handle, video, lyric, vocal, accompaniment, clock, 0);
}

HOST_API bool show_host_load(Handle handle, Text video, Text lyric, Text vocal, Text accompaniment) {
    return show_host_load_with_clock(handle, video, lyric, vocal, accompaniment, 0);
}

HOST_API void show_host_play(Handle handle) {
    if (auto host = session(handle)) host->play();
}
HOST_API void show_host_pause(Handle handle) {
    if (auto host = session(handle)) host->pause();
}
HOST_API void show_host_stop(Handle handle) {
    if (auto host = session(handle)) host->stop();
}
HOST_API void show_host_seek(Handle handle, double position) {
    if (auto host = session(handle)) host->seek(position, false);
}
HOST_API void show_host_replay(Handle handle) {
    if (auto host = session(handle)) host->seek(0., true);
}
HOST_API void show_host_set_volume(Handle handle, int volume) {
    if (auto host = session(handle)) host->setVolume(volume);
}
HOST_API void show_host_set_key_semitones(Handle handle, int semitones) {
    if (auto host = session(handle)) host->setKey(semitones);
}
HOST_API void show_host_set_audio_clock_offset(Handle handle, double offset) {
    if (auto host = session(handle)) host->setOffset(offset);
}
HOST_API bool show_host_set_audio_track(Handle handle, int index) {
    auto host = session(handle);
    return host && host->setTrack(index);
}
HOST_API double show_host_get_position(Handle handle) {
    auto host = session(handle);
    return host ? host->position.load() : 0.;
}
HOST_API double show_host_get_duration(Handle handle) {
    auto host = session(handle);
    return host ? host->duration.load() : 0.;
}
HOST_API int show_host_get_state(Handle handle) {
    auto host = session(handle);
    return host ? static_cast<int>(host->state.load()) : 0;
}
HOST_API bool show_host_is_buffering(Handle handle) {
    auto host = session(handle);
    return host && host->buffering;
}
HOST_API bool kirakara_android_playback_failed(Handle handle) {
    auto host = session(handle);
    return !host || host->failed;
}
HOST_API uint32_t show_host_get_width(Handle handle) { return session(handle) ? 1280 : 0; }
HOST_API uint32_t show_host_get_height(Handle handle) { return session(handle) ? 720 : 0; }
HOST_API bool show_host_set_idle_background_image(Handle handle, Text path) {
    auto host = session(handle);
    return host && host->setIdle(utf8(path));
}

} // namespace kirakara::show::android
