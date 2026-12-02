#pragma once

#include "kirakara/show/types.hpp"

#include <cstddef>
#include <span>

namespace kirakara::show {

// Copies and annotates structured lines with the paragraph/slot replacement
// semantics used by the Kirakara Player Demo DOM preview.
[[nodiscard]] PreparedDocument prepare_timeline(
    std::span<const LyricLine> source,
    const EngineConfig& config = {});

// Compiles valid document.pages once after legacy timing/paragraph preparation.
// Group ownership stays local to this call; playback only reads page_frames.
void prepare_pagination(PreparedDocument& document, const EngineConfig& config,
    std::vector<std::string>& warnings);

// Shared lyric-space anchors for drawing and Cast coverage. Paged placement is
// explicit; the container index is only a slot for legacy frames.
[[nodiscard]] float line_layout_y(const LineState& state, std::size_t legacy_slot,
    float line1_y, float line2_y) noexcept;
[[nodiscard]] float line_layout_x(const LineState& state, std::size_t legacy_slot,
    float line1_x, float line2_right, float line_width) noexcept;

[[nodiscard]] double temporal_progress(
    Seconds time,
    Seconds start_time,
    Seconds end_time) noexcept;

// Maps timed ruby syllables across all base characters in a ruby group.
[[nodiscard]] double grouped_character_progress(
    std::span<const LyricChar> group_chars,
    std::span<const TimedText> ruby_timing,
    std::size_t character_index,
    Seconds time) noexcept;

[[nodiscard]] double line_opacity(
    const LyricLine& line,
    Seconds time,
    const EngineConfig& config) noexcept;

[[nodiscard]] std::array<double, 4> indicator_opacities(
    const LyricLine& line,
    Seconds time,
    const EngineConfig& config) noexcept;

[[nodiscard]] FrameState evaluate_frame(
    const PreparedDocument& document,
    Seconds time,
    const EngineConfig& config = {});

} // namespace kirakara::show
