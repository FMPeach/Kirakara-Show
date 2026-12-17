#pragma once

#include "kirakara/show/skia/hud_state.hpp"

#include <CoreVideo/CoreVideo.h>

#include <memory>
#include <string>

namespace kirakara::show::macos {

struct Frame {
    CVPixelBufferRef video{};
    double time{};
    unsigned width{};
    unsigned height{};
    bool audience{};
    skia::HudState hud;
    skia::HudClockInput clock;
    skia::HudActionEvent action;
    skia::AnnouncementText announcement;
};

class Stage {
public:
    Stage();
    ~Stage();

    Stage(const Stage&) = delete;
    Stage& operator=(const Stage&) = delete;
    Stage(Stage&&) noexcept;
    Stage& operator=(Stage&&) noexcept;

    bool load(const std::string& lyric);
    CVPixelBufferRef render(const Frame& frame);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}
