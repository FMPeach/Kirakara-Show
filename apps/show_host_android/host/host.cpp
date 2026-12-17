#include "session.hpp"
#include <include/core/SkString.h>

namespace kirakara::show::android {
namespace {

using Text = const char16_t*;
using Handle = void*;
static_assert(sizeof(bool) == 1 && sizeof(int) == 4 && sizeof(Handle) == 8);

std::shared_ptr<Session> session(Handle handle) {
    return std::dynamic_pointer_cast<Session>(find(reinterpret_cast<intptr_t>(handle)));
}

std::string utf8(Text text) {
    SkString result;
    while (text && *text) {
        uint32_t code = *text++;
        if (code >= 0xd800 && code < 0xdc00 && *text >= 0xdc00 && *text < 0xe000) {
            code = 0x10000 + ((code - 0xd800) << 10) + (*text++ - 0xdc00);
        } else if (code >= 0xd800 && code < 0xe000) code = 0xfffd;
        result.appendUnichar(code);
    }
    return {result.c_str(), result.size()};
}

} // namespace

HOST_API Handle show_host_create() {
    if (!jvm) return nullptr;
    return reinterpret_cast<Handle>(publish(std::make_shared<Session>()));
}

HOST_API void show_host_destroy(Handle handle) {
    auto entry = std::dynamic_pointer_cast<Session>(withdraw(reinterpret_cast<intptr_t>(handle)));
    if (entry) entry->close();
}

HOST_API void Java_moe_kirakara_app_NativeStage_retire(JNIEnv*, jobject, jlong id) {
    show_host_destroy(reinterpret_cast<Handle>(id));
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
