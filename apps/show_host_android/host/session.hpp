#pragma once
#include "bridge.hpp"
#include "../stage/frame_loop.hpp"
#include "../media/media.hpp"
#include <include/core/SkImage.h>

namespace kirakara::show::android {

class Session final : public Output {
public:
    Session();
    ~Session() override;
    void close();
    bool surface(ANativeWindow*, int64_t generation) override;
    bool load(host::Program source, bool seamless);
    void play();
    void pause();
    void stop();
    void seek(double seconds, bool replay);
    void setVolume(int value);
    void setKey(int value);
    void setOffset(double value);
    bool setTrack(int track);
    bool setIdle(std::string path);

    // Pollers never touch MediaCodec, AAudio or GL.
    std::atomic<double> position{}, duration{};
    std::atomic<host::State> state{host::State::idle};
    std::atomic<bool> failed{}, buffering{};

private:
    bool init(JNIEnv*);
    void schedule();
    void tick();
    void update();
    void clearFrame();

    std::atomic<uint64_t> requested_{};
    std::atomic<bool> closed_{};
    std::atomic<unsigned> tracks_{};
    int64_t surfaceGeneration_{};
    bool attached_{};
    host::Playback<Media> playback_;
    sk_sp<SkImage> idle_;
    std::unique_ptr<Graphics> graphics_;
    FrameLoop loop_;
};

} // namespace kirakara::show::android
