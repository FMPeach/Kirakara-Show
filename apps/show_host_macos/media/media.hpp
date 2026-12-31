#pragma once

#include <CoreVideo/CoreVideo.h>

#include <memory>
#include <string>

namespace kirakara::show::macos {

class Media {
public:
    Media();
    ~Media();

    Media(const Media&) = delete;
    Media& operator=(const Media&) = delete;
    Media(Media&&) noexcept;
    Media& operator=(Media&&) noexcept;

    bool load(const std::string& video,
              const std::string& vocal,
              const std::string& accompaniment,
              int clockMode);
    void play();
    void pause();
    void seek(double seconds);
    void set_volume(int percent);
    void set_key(int semitones);
    bool set_track(int index);
    void set_casting(bool enabled);
#ifdef KIRAKARA_BUILD_IOS_HOST
    void set_airplay_active(bool active);
#endif
    void read_cast_audio(float* stereo, unsigned frames);

    double position() const;
    double duration() const;
    bool ended() const;
    bool failed() const;
    bool buffering() const;
    unsigned width() const;
    unsigned height() const;

    CVPixelBufferRef copy_frame();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}
