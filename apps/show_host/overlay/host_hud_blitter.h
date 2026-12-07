#pragma once
#include "host_hud_renderer.h"
#include "kirakara/show/win32/program_region.hpp"
#include <memory>

// Imports the cached card into the destination D2D resource domain. No readback.
class HostHudBlitter {
public:
    HostHudBlitter();
    ~HostHudBlitter();
    bool draw(void* context, const HostHudFrame& card,
        const kirakara::show::win32::PixelRect* clip = nullptr,
        bool respect_transform = false);
    void reset();
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// BGRA Cast retains the program drawing and background source. A held frame
// repaints only old/new HUD rectangles; raw video is restored before text.
class HostHudRetainedBgraLayer {
public:
    HostHudRetainedBgraLayer();
    ~HostHudRetainedBgraLayer();
    void set_program(const kirakara::show::win32::StageBackground& background,
        const kirakara::show::win32::RecordedDrawing* foreground);
    bool apply(void* context, const HostHudLayers& layers, bool clean_frame_changed, bool& changed);
    void reset();
    std::uint64_t program_updates() const noexcept;
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
