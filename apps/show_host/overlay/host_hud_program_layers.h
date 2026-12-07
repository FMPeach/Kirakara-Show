#pragma once
#include "host_hud_renderer.h"
#include "kirakara/show/win32/unified_stage_renderer.hpp"

// Audience-only regional patches; never writes the immutable preview frame.
class HostHudProgramLayers {
public:
    HostHudProgramLayers();
    ~HostHudProgramLayers();
    bool apply(const kirakara::show::win32::UnifiedStageProgramDrawing& program,
        HostHudLayers& layers);
    void reset();
    std::uint64_t compositions() const noexcept;
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
