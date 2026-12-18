#include "../apps/show_host_macos/stage/audience.hpp"
#include "../apps/show_host_macos/cast/cast_video.hpp"
#include "../apps/show_host_macos/media/media.hpp"
#include "../apps/show_host_macos/stage/stage.hpp"
#include "../apps/show_host/cast/aac_adts_packetizer.h"

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <future>
#include <iostream>
#include <thread>

extern "C" {
void* show_host_create();
void show_host_destroy(void*);
bool show_host_load(void*, const char16_t*, const char16_t*, const char16_t*, const char16_t*);
void show_host_stop(void*);
void show_host_set_volume(void*, int);
bool show_host_start_cast_stream(void*, std::uint16_t);
std::uint16_t show_host_get_cast_stream_port(void*);
void show_host_stop_cast_stream(void*);
}

namespace {

using namespace std::chrono_literals;

void expect(bool value, const char* message) {
    if (value) return;
    std::cerr << message << '\n';
    std::exit(1);
}

template<class Predicate>
void wait_until(Predicate ready, const char* message) {
    const auto deadline = std::chrono::steady_clock::now() + 5s;
    while (!ready()) {
        expect(std::chrono::steady_clock::now() < deadline, message);
        std::this_thread::sleep_for(2ms);
    }
}

std::promise<void> loading, finish_load;
std::atomic<bool> casting{}, fail_next_aac{}, fail_video_start{};
std::atomic<int> restored_volume{-1};
std::atomic<unsigned> packets{};

}  // namespace

// Test-only link substitutes. Keep host.mm, cast.mm, the AAC converter and
// CastHttp intact. Fail packetization on the actual worker, never via stop().
bool AacAdtsPacketizer::append_frame(const AacAdtsConfig&, const std::uint8_t* data,
        std::size_t size, std::vector<std::uint8_t>& out) {
    if (fail_next_aac.exchange(false)) return false;
    out.assign(data, data + size);
    ++packets;
    return true;
}

namespace kirakara::show::skia {
FontCollection load_font_directory(const std::string&) { return {}; }
}

namespace kirakara::show::macos {

struct Media::Impl { int volume{}; };
Media::Media() : impl_(std::make_unique<Impl>()) {}
Media::~Media() = default;
bool Media::load(const std::string& video, const std::string&, const std::string&, int) {
    if (video == "pending") {
        loading.set_value();
        finish_load.get_future().wait();
    }
    return true;
}
void Media::set_volume(int volume) { impl_->volume = volume; }
void Media::set_casting(bool enabled) {
    casting = enabled;
    if (!enabled) restored_volume = impl_->volume;
}
void Media::play() {}
void Media::pause() {}
void Media::seek(double) {}
void Media::set_key(int) {}
bool Media::set_track(int) { return true; }
void Media::read_cast_audio(float*, unsigned) {}
double Media::position() const { return 0; }
double Media::duration() const { return 60; }
bool Media::ended() const { return false; }
bool Media::buffering() const { return false; }
unsigned Media::width() const { return 0; }
CVPixelBufferRef Media::copy_frame() { return nullptr; }

struct Stage::Impl {};
Stage::Stage(const skia::FontCollection&) {}
Stage::~Stage() = default;
bool Stage::load(const std::string&) { return true; }
CVPixelBufferRef Stage::render(const Frame&) { return nullptr; }

struct Audience::Impl {};
Audience::Audience(std::function<CVPixelBufferRef()>) {}
Audience::~Audience() = default;
void Audience::set_visible(bool) {}
void Audience::set_rect(int, int, unsigned, unsigned) {}

struct CastVideo::Impl {};
CastVideo::CastVideo() = default;
CastVideo::~CastVideo() = default;
bool CastVideo::start(unsigned, unsigned, unsigned,
        std::function<void(std::vector<uint8_t>, int64_t, bool)>) {
    return !fail_video_start.exchange(false);
}
bool CastVideo::encode(CVPixelBufferRef, int64_t, bool) { return true; }

}  // namespace kirakara::show::macos

int main() {
    @autoreleasepool {
        auto* host = show_host_create();
        expect(host != nullptr, "creating Host failed");
        auto pending = std::async(std::launch::async, [host] {
            return show_host_load(host, u"pending", u"", u"", u"");
        });
        expect(loading.get_future().wait_for(5s) == std::future_status::ready,
            "pending load did not start");
        show_host_stop(host);
        finish_load.set_value();
        expect(!pending.get(), "stale load replaced the program after stop");

        expect(show_host_load(host, u"song", u"", u"", u""), "load failed");
        show_host_set_volume(host, 37);
        const auto port = [host] { return show_host_get_cast_stream_port(host); };
        const auto start = [&](std::uint16_t requested) {
            expect(show_host_start_cast_stream(host, requested), "first start attempt failed");
            expect(port() && (!requested || port() == requested) && casting,
                "Cast did not bind the requested port and silence local output");
            const auto before = packets.load();
            wait_until([&] { return packets > before; }, "AAC worker did not produce a packet");
        };
        fail_video_start = true;
        expect(!show_host_start_cast_stream(host, 0) && !port() && !casting,
            "failed encoder startup exposed a stream or silenced local output");
        start(0);
        const auto original_port = port();
        expect(show_host_start_cast_stream(host, original_port), "same-port start was not idempotent");
        show_host_stop_cast_stream(host);
        show_host_stop_cast_stream(host);
        expect(!port() && !casting && restored_volume == 37, "normal stop did not restore volume");

        start(original_port);
        show_host_set_volume(host, 46);
        fail_next_aac = true;
        wait_until([&] { return !port() && !casting && restored_volume == 46; },
            "worker failure did not restore the latest local volume without a stop command");
        start(original_port);

        // Retry immediately when HTTP stops, without waiting for async Host cleanup.
        show_host_set_volume(host, 53);
        fail_next_aac = true;
        wait_until([&] { return !port(); }, "worker failure did not release HTTP");
        start(original_port);
        expect(restored_volume == 53 && casting && port() == original_port,
            "expired session was not reclaimed or late cleanup disrupted its replacement");
        show_host_stop_cast_stream(host);
        expect(!port() && !casting && restored_volume == 53, "restarted session did not stop");
        show_host_destroy(host);
    }
}
