#pragma once
#include "../../apps/show_host/overlay/host_hud_renderer.h"
#include "kirakara/show/win32/unified_stage_renderer.hpp"

// Test-only reference of the previous Native regional composition path.
class LegacyNativeHudProgramLayers {
public:
    LegacyNativeHudProgramLayers();
    ~LegacyNativeHudProgramLayers();
    bool apply(const kirakara::show::win32::UnifiedStageProgramDrawing& program,
        HostHudLayers& layers);
    void reset();
    std::uint64_t compositions() const noexcept;
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
