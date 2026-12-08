#pragma once

#include "kirakara/show/win32/stage_compositor.hpp"
#include "kirakara/show/win32/recorded_drawing.hpp"

namespace kirakara::show::win32 {

// Draws a retained, still-owned background. Source views are cached per target.
class ProgramBackgroundPainter {
public:
    ProgramBackgroundPainter();
    ~ProgramBackgroundPainter();
    [[nodiscard]] bool draw(void* context, const StageBackground& background,
        const PixelRect& clip);
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// Optional small audience-output patch. Program drawing and clean Stage frames
// are shared; only this rectangle is replayed over an inserted generic layer.
class ProgramRegion {
public:
    using DrawUnderlay = bool(*)(void* context, void* user);
    [[nodiscard]] bool compose(const D3D11TextureSurface& resource_domain,
        const StageBackground& background, const RecordedDrawing& foreground,
        const PixelRect& rect, DrawUnderlay draw_underlay, void* user);
    [[nodiscard]] void* texture() noexcept { return surface_.native_texture(); }
    [[nodiscard]] std::uint64_t revisions() const noexcept { return revisions_; }
private:
    D3D11TextureSurface surface_;
    ProgramBackgroundPainter background_;
    std::uint64_t revisions_{};
};
} // namespace kirakara::show::win32
