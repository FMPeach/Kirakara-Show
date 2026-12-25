#include "session.hpp"
#include <include/codec/SkPngDecoder.h>
#include <include/core/SkCanvas.h>
#include <include/core/SkData.h>
#include <include/core/SkSurface.h>

namespace kirakara::show::android {

Session::Session(skia::FontCollection fonts)
    : fonts_(std::move(fonts)), standby_(fonts_), loop_(jvm) {}
Session::~Session() { close(); }

void Session::close() {
    if (closed_.exchange(true)) return;
    standby_.clear();
    ++requested_;
    ++castRevision_;
    loop_.sync([this](JNIEnv*) {
        loop_.animate({});
        playback_.stop();
        transitionFrame_.reset();
        if (cast_) graphics_->bind(nullptr);
        castPort = 0;
        cast_.reset();
        hud_.reset();
        if (preview_) ANativeWindow_release(preview_);
        preview_ = nullptr;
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
        if (window) ANativeWindow_acquire(window);
        if (preview_) ANativeWindow_release(preview_);
        preview_ = window;
        if (cast_) { ok = true; return; }
        ok = graphics_->bind(window);
        attached_ = ok && window;
        if (attached_) {
            if (playback_.media) schedule();
            else clearFrame();
        }
    });
    return ok;
}

bool Session::startCast(uint16_t port) {
    if (closed_ || castPort) return false;
    const auto revision = ++castRevision_;
    // Codec negotiation and listening happen on the App load isolate while
    // playback is still local. Only the surface hand-off needs the GL thread.
    for (const auto& profile : castProfiles) {
        if (revision != castRevision_ || closed_) break;
        auto output = std::make_unique<Cast>(profile);
        if (!output->open(port)) continue;
        bool accepted = false;
        loop_.sync([&](JNIEnv* env) {
            if (closed_ || revision != castRevision_ || cast_ || !init(env) || !graphics_->canEncode()) return;
            auto hud = std::make_unique<AudienceRenderer>();
            if (!hud->init(fonts_) || output->failed) return;
            if (!graphics_->bind(output->surface())) {
                attached_ = graphics_->bind(preview_) && preview_;
                if (attached_ && !playback_.media) clearFrame();
                return;
            }
            attached_ = false;
            hud_ = std::move(hud);
            cast_ = std::move(output);
            lastImageNs_ = -1;
            if (playback_.media) playback_.media->setCasting(true);
            castPort = cast_->port();
            accepted = true;
            schedule();
        });
        if (accepted) return true;
    }
    return false;
}

void Session::restorePreview() {
    if (!cast_) return;
    loop_.animate({}); // Drop the deadline callback before releasing Cast.
    transitionFrame_.reset();
    if (playback_.media) playback_.media->setCasting(false);
    attached_ = graphics_->bind(preview_) && preview_;
    hud_.reset();
    cast_.reset();
    castPort = 0;
    if (playback_.media) schedule();
    else clearFrame();
}

void Session::stopCast() {
    ++castRevision_;
    loop_.sync([this](JNIEnv*) { restorePreview(); });
}

void Session::hud(std::function<void(Audience&)> update) {
    loop_.post([this, change = std::move(update)](JNIEnv*) {
        if (!closed_) change(audience_);
    });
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
        if (!prepared->open(std::move(source), fonts_) || request != requested_) return false;
        prepared->primeAudio();
    }
    bool ok = false;
    loop_.sync([&](JNIEnv* env) {
        if (closed_ || request != requested_ || !init(env)) return;
        auto next = std::make_shared<Media>();
        if (!cast_) loop_.animate({});
        // The swapped EGL back buffer is undefined. Recompose once while the
        // outgoing decoder's texture is still valid, never on steady-state ticks.
        if (!seamless) transitionFrame_.reset();
        else if (cast_ && playback_.media && playback_.media->ready() &&
                 lastImageNs_ >= 0 && drawCast(true)) {
            transitionFrame_ = graphics_->snapshot();
        }
        playback_.stop(); // only one hardware decoder may target the external texture
        playback_.generation = request;
        tracks_ = prepared->available;
        if (!next->start(*prepared, *graphics_, !!cast_) || closed_ || request != requested_) {
            transitionFrame_.reset();
            failed = true;
            tracks_ = 0;
            update();
            return;
        }
        if (!cast_ && !seamless && attached_ && graphics_->begin(0, 0, 0)) graphics_->present();
        playback_.replace(std::move(next));
        failed = false;
        update();
        schedule();
        ok = true;
    });
    return ok;
}

void Session::clearFrame() {
    if (cast_ || !attached_) return;
    if (drawIdle(nullptr)) graphics_->present();
}

bool Session::drawIdle(const host::HudLayers* hud) {
    auto* canvas = graphics_->begin(0, 0, 0);
    if (!canvas) return false;
    if (idle_) canvas->drawImageRect(idle_.get(), SkRect::MakeWH(graphics_->width(), graphics_->height()),
        SkSamplingOptions(SkFilterMode::kLinear), nullptr);
    return !hud || (host::draw_hud_below_program(canvas, *hud) &&
                    host::draw_hud_above_program(canvas, *hud));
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
    if (closed_) return;
    const auto frame = [this](int64_t ns) { tick(ns); };
    if (cast_) loop_.animate(frame, [this] { return cast_->nextDeadlineNs(); });
    else if (playback_.media) loop_.animate(frame);
}

bool Session::drawCast(bool ready) {
    if (!ready && transitionFrame_) {
        auto* canvas = graphics_->begin(0, 0, 0);
        if (!canvas) return false;
        canvas->drawImage(transitionFrame_, 0, 0);
        return true;
    }
    auto* media = playback_.media.get();
    const auto layers = hud_->render(audience_, graphics_->width(), graphics_->height(),
        {playback_.instance, playback_.discontinuity, media ? media->position() : 0.,
         media ? media->duration() : 0., Audience::seconds(), ready,
         ready && playback_.state == host::State::playing && !media->waiting(), ready, false});
    return ready ? media->draw(*graphics_, playback_.offset, &layers) : drawIdle(&layers);
}

void Session::tick(int64_t nowNs) {
    auto* media = playback_.media.get();
    if (closed_ || (!media && !cast_)) { loop_.animate({}); return; }
    if (cast_ && cast_->failed) { restorePreview(); return; }
    if (cast_ && !cast_->due(nowNs)) return;
    const bool ready = media && media->advance(*graphics_);
    if (cast_) {
        if (ready || !media || media->failed()) transitionFrame_.reset();
        // Keep emitting pictures, PCM and PCR while the next decoder primes.
        // Ordinary seek and startup retain their original short grace period.
        if (transitionFrame_ || ready || !media || media->failed() || lastImageNs_ < 0 ||
                nowNs - lastImageNs_ >= 60000000) {
            if (!drawCast(ready) || !graphics_->present(cast_->timestampNs())) { restorePreview(); return; }
            lastImageNs_ = ready || transitionFrame_ ? nowNs : -1;
        }
        if (ready) media->presented();
        if (!cast_->submitAudio(ready ? media : nullptr)) { restorePreview(); return; }
        if (!media) return;
    } else if (ready) {
        if (attached_ && (!media->draw(*graphics_, playback_.offset, nullptr) || !graphics_->present())) {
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
    if (!cast_ && (failed || (media->ready() && playback_.state != host::State::playing))) loop_.animate({});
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
        if (!cast_) loop_.animate({});
        playback_.stop();
        transitionFrame_.reset();
        lastImageNs_ = -1;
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
