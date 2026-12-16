#pragma once

#include <CoreVideo/CoreVideo.h>

#include <functional>
#include <memory>

namespace kirakara::show::macos {

class Audience {
public:
    explicit Audience(std::function<CVPixelBufferRef()> render);
    ~Audience();

    Audience(const Audience&) = delete;
    Audience& operator=(const Audience&) = delete;
    Audience(Audience&&) noexcept;
    Audience& operator=(Audience&&) noexcept;

    void set_rect(int x, int y, unsigned width, unsigned height);
    void set_visible(bool visible);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}
