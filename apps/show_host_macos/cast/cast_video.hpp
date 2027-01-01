#pragma once

#include <CoreVideo/CoreVideo.h>

#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

namespace kirakara::show::macos {

class CastVideo {
public:
    CastVideo();
    ~CastVideo();

    CastVideo(const CastVideo&) = delete;
    CastVideo& operator=(const CastVideo&) = delete;
    CastVideo(CastVideo&&) noexcept;
    CastVideo& operator=(CastVideo&&) noexcept;

    bool start(unsigned width,
               unsigned height,
               unsigned fps,
               std::function<void(std::vector<uint8_t>, int64_t, bool)> output);
    bool encode(CVPixelBufferRef frame, int64_t pts90k, bool force_keyframe);
    unsigned frame_rate() const { return frame_rate_; }
    bool using_software() const { return software_; }

private:
    unsigned frame_rate_{};
    bool software_{};
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}
