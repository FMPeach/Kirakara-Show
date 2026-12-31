#pragma once

#include "../../show_host_shared/overlay/hud_state.hpp"
#include "kirakara/show/skia/font_directory.hpp"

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
    bool static_program{};
    host::HudState hud;
    host::HudClockInput clock;
    host::HudActionEvent action;
    host::AnnouncementText announcement;
};

class Stage {
public:
    explicit Stage(const skia::FontCollection& fonts = {});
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
