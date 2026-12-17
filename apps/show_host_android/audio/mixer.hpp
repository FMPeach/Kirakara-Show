#pragma once

#include "../media/source.hpp"
#include <array>
#include <memory>

namespace kirakara::show::android {

constexpr int sampleRate = 48000;
constexpr int blockFrames = 480;

struct Stereo {
    float left, right;
};

using AudioSources = std::array<std::unique_ptr<Source>, 2>;

// Called only by the producer. Inactive tracks retain their extractor but no decoder.
class Mixer {
public:
    explicit Mixer(AudioSources sources);
    ~Mixer();
    bool read(Stereo* out, int count, int64_t frame, int track, int semitones);
    int64_t audioEnd() const;
private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace kirakara::show::android
