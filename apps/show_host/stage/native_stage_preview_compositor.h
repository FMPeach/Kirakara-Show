#pragma once
#include "kirakara/show/win32/unified_stage_renderer.hpp"
#include <cstdint>
#include <memory>

// Producer-thread compositor for the existing keyed-mutex preview texture.
// The caller owns key 0 while drawing and transfers key 1 only on success.
class NativeStagePreviewCompositor {
public:
    NativeStagePreviewCompositor();
    ~NativeStagePreviewCompositor();
    bool compose(const kirakara::show::win32::UnifiedStageProgramFrame& program,
        void* destination_texture);
    void reset();
    std::uint64_t compositions() const noexcept;
    std::int32_t last_error() const noexcept;
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
