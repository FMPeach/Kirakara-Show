#pragma once
#include "bridge.hpp"
#include "../stage/frame_loop.hpp"
#include "../media/media.hpp"
#include "../media/standby.hpp"
#include "../cast/cast.hpp"
#include "../overlay/audience.hpp"
#include <include/core/SkImage.h>

namespace kirakara::show::android {

class Session final : public Output {
public:
    explicit Session(skia::FontCollection fonts);
    ~Session() override;
    void close();
    bool surface(ANativeWindow*, int64_t generation) override;
    bool load(host::Program source, bool seamless);
    bool prepare(host::Program source);
    void play();
    void pause();
    void stop();
    void seek(double seconds, bool replay);
    void setVolume(int value);
    void setKey(int value);
    void setOffset(double value);
    bool setTrack(int track);
    bool setIdle(std::string path);
    bool startCast(uint16_t port);
    void stopCast();
    void hud(std::function<void(Audience&)> update);
    std::atomic<uint16_t> castPort{};

    // Pollers never touch MediaCodec, AAudio or GL.
    std::atomic<double> position{}, duration{};
    std::atomic<host::State> state{host::State::idle};
    std::atomic<bool> failed{}, buffering{};

private:
    bool init(JNIEnv*);
    void schedule();
    void tick(int64_t vsyncNs);
    void update();
    void clearFrame();
    void restorePreview();
    bool drawIdle(const host::HudLayers* hud);
    bool drawCast(bool ready);

    std::atomic<uint64_t> requested_{};
    std::atomic<bool> closed_{};
    std::atomic<unsigned> tracks_{};
    const skia::FontCollection fonts_;
    Standby standby_;
    int64_t surfaceGeneration_{};
    bool attached_{};
    ANativeWindow* preview_{};
    std::atomic<uint64_t> castRevision_{};
    std::unique_ptr<Cast> cast_;
    int64_t lastImageNs_{};
    sk_sp<SkImage> transitionFrame_;
    Audience audience_;
    std::unique_ptr<AudienceRenderer> hud_;
    host::Playback<Media> playback_;
    sk_sp<SkImage> idle_;
    std::unique_ptr<Graphics> graphics_;
    FrameLoop loop_;
};

} // namespace kirakara::show::android
