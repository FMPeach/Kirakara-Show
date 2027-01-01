#pragma once

#include <CoreVideo/CoreVideo.h>

#include <cstdint>
#include <functional>
#include <memory>

namespace kirakara::show::macos {

class Cast {
public:
#ifdef KIRAKARA_BUILD_IOS_HOST
    using Render = std::function<CVPixelBufferRef(CVPixelBufferRef)>;
#else
    using Render = std::function<CVPixelBufferRef()>;
#endif
    using ReadAudio = std::function<void(float*, unsigned)>;

    Cast();
    ~Cast();
    bool start(uint16_t port, Render render, ReadAudio read, std::function<void()> on_failure);
    uint16_t port() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}
