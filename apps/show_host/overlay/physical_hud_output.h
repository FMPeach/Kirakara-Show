#pragma once

#include <cstdint>
#include <memory>
#include "kirakara/show/win32/unified_stage_renderer.hpp"

struct HostHudLayers;

// Host-owned scene on the existing Stage HWND. All five surfaces share one
// device and transaction: background, ticker, card, program ink, action HUD.
class PhysicalHudOutput {
public:
    PhysicalHudOutput();
    ~PhysicalHudOutput();
    PhysicalHudOutput(const PhysicalHudOutput&) = delete;
    PhysicalHudOutput& operator=(const PhysicalHudOutput&) = delete;

    [[nodiscard]] bool initialize(void* hwnd, void* d3d_device);
    [[nodiscard]] bool present(const HostHudLayers& layers);
    [[nodiscard]] bool present_program(
        const kirakara::show::win32::UnifiedStageProgramFrame& program,
        const HostHudLayers& layers);
    [[nodiscard]] bool resize(std::uint32_t width, std::uint32_t height);
    [[nodiscard]] bool recover_output();
    [[nodiscard]] std::uint64_t output_revision() const noexcept;
    [[nodiscard]] kirakara::show::StageFrameTiming last_timing() const noexcept;
    [[nodiscard]] kirakara::show::win32::UnifiedStageProgramFrame program_frame() const noexcept;
    void shutdown() noexcept;
    [[nodiscard]] bool initialized() const noexcept;
    [[nodiscard]] std::uint64_t submissions() const noexcept;
    [[nodiscard]] std::uint64_t program_submissions() const noexcept;
    [[nodiscard]] std::int32_t last_error() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
