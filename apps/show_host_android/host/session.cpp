#include "session.hpp"
#include <include/codec/SkPngDecoder.h>
#include <include/core/SkCanvas.h>
#include <include/core/SkData.h>
#include <include/core/SkSurface.h>

namespace kirakara::show::android {

Session::Session() : loop_(jvm) {}
Session::~Session() { close(); }

void Session::close() {
    if (closed_.exchange(true)) return;
    standby_.clear();
    ++requested_;
    loop_.sync([this](JNIEnv*) {
        loop_.animate({});
        playback_.stop();
        graphics_.reset();
        attached_ = false;
    });
}

bool Session::init(JNIEnv* env) {
    if (graphics_) return true;
    auto next = std::make_unique<Graphics>(env);
    if (!next->init(videoInputClass)) return false;
    graphics_ = std::move(next);
    return true;
}

bool Session::surface(ANativeWindow* window, int64_t generation) {
    bool ok = false;
    loop_.sync([&](JNIEnv* env) {
        if (closed_ || (!window && generation != surfaceGeneration_) ||
                (window && generation < surfaceGeneration_)) return;
        if (!init(env)) return;
        surfaceGeneration_ = generation;
        ok = graphics_->bind(window);
        attached_ = ok && window;
        if (attached_) {
            if (playback_.media) schedule();
            else clearFrame();
        }
    });
    return ok;
}

bool Session::prepare(host::Program source) {
    if (closed_) return false;
    if (source.video.empty()) {
        standby_.clear();
        return true;
    }
    return standby_.request(std::move(source));
}

bool Session::load(host::Program source, bool seamless) {
    const auto request = ++requested_;
    if (closed_) return false;
    auto prepared = standby_.take(source);
    if (!prepared || (prepared->audio && prepared->audio->clock().failed)) {
        prepared = std::make_unique<Prepared>();
        if (!prepared->open(std::move(source)) || request != requested_) return false;
        prepared->primeAudio();
    }
    bool ok = false;
    loop_.sync([&](JNIEnv* env) {
        if (closed_ || request != requested_ || !init(env)) return;
        auto next = std::make_shared<Media>();
        loop_.animate({});
        playback_.stop(); // only one hardware decoder may target the external texture
        playback_.generation = request;
        tracks_ = prepared->available;
        if (!next->start(*prepared, *graphics_) || closed_ || request != requested_) {
            failed = true;
            tracks_ = 0;
            update();
            return;
        }
        if (!seamless && attached_ && graphics_->begin(0, 0, 0)) graphics_->present();
        playback_.replace(std::move(next));
        failed = false;
        update();
        schedule();
        ok = true;
    });
    return ok;
}

void Session::clearFrame() {
    if (!attached_) return;
    auto* canvas = graphics_->begin(0, 0, 0);
    if (!canvas) return;
    if (idle_) canvas->drawImageRect(idle_.get(), SkRect::MakeWH(graphics_->width(), graphics_->height()),
        SkSamplingOptions(SkFilterMode::kLinear), nullptr);
    graphics_->present();
}

bool Session::setIdle(std::string path) {
    if (closed_) return false;
    loop_.post([this, path = std::move(path)](JNIEnv*) {
        idle_.reset();
        auto data = path.empty() ? nullptr : SkData::MakeFromFileName(path.c_str());
        if (data && SkPngDecoder::IsPng(data->data(), data->size())) {
            SkCodec::Result result;
            auto codec = SkPngDecoder::Decode(std::move(data), &result);
            if (codec && codec->dimensions().width() <= 4096 && codec->dimensions().height() <= 4096) {
                auto [image, decoded] = codec->getImage();
                if (image && decoded == SkCodec::kSuccess) {
                    auto resized = SkSurfaces::Raster(SkImageInfo::MakeN32Premul(1280, 720));
                    if (resized) {
                        resized->getCanvas()->drawImageRect(image.get(), SkRect::MakeWH(1280, 720),
                            SkSamplingOptions(SkFilterMode::kLinear), nullptr);
                        idle_ = resized->makeImageSnapshot();
                    }
                }
            }
        }
        if (!playback_.media) clearFrame();
    });
    return true;
}

void Session::schedule() {
    if (!closed_ && playback_.media) loop_.animate([this](int64_t) { tick(); });
}

void Session::tick() {
    auto* media = playback_.media.get();
    if (!media || closed_) { loop_.animate({}); return; }
    if (media->advance(*graphics_)) {
        if (attached_ && (!media->draw(*graphics_, playback_.offset) || !graphics_->present())) {
            graphics_->bind(nullptr);
            attached_ = false;
        }
        media->presented();
    }
    if (media->failed()) {
        failed = true;
        playback_.state = host::State::stopped;
    }
    update();
    if (failed || (media->ready() && playback_.state != host::State::playing)) loop_.animate({});
}

void Session::update() {
    position = playback_.media ? playback_.media->position() : 0.;
    duration = playback_.media ? playback_.media->duration() : 0.;
    state = playback_.current_state();
    buffering = playback_.media && state == host::State::playing && playback_.media->waiting();
}

void Session::play() {
    loop_.post([this](JNIEnv*) {
        if (closed_ || !playback_.media) return;
        playback_.play();
        update();
        schedule();
    });
}

void Session::pause() {
    loop_.post([this](JNIEnv*) {
        playback_.pause();
        update();
    });
}

void Session::stop() {
    ++requested_;
    standby_.clear();
    loop_.post([this](JNIEnv*) {
        loop_.animate({});
        playback_.stop();
        failed = false;
        tracks_ = 0;
        clearFrame();
        update();
    });
}

void Session::seek(double value, bool replay) {
    loop_.post([this, value, replay](JNIEnv*) {
        if (replay) playback_.replay();
        else playback_.seek(value);
        update();
        schedule();
    });
}

void Session::setVolume(int v) {
    loop_.post([this, v](JNIEnv*) { playback_.set_volume(v); });
}
void Session::setKey(int v) {
    loop_.post([this, v](JNIEnv*) { playback_.set_key(v); });
}
void Session::setOffset(double offset) {
    loop_.post([this, offset](JNIEnv*) { playback_.set_offset(offset); schedule(); });
}
bool Session::setTrack(int track) {
    if (track < 0 || track > 1 || !(tracks_.load() & (1u << track))) return false;
    const auto request = requested_.load();
    loop_.post([this, track, request](JNIEnv*) {
        if (playback_.media && playback_.generation == request) playback_.media->track(track);
    });
    return true;
}

} // namespace kirakara::show::android
