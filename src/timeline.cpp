#include "kirakara/show/timeline.hpp"

#include <algorithm>
#include <cmath>
#include <limits>

namespace kirakara::show {
namespace {

constexpr Seconds kWalkProtect = 1.0;
constexpr Seconds kProtectMinMargin = 2.5;

double clamp01(double value) noexcept {
    return std::clamp(value, 0.0, 1.0);
}

void infer_line_bounds(LyricLine& line) {
    if (line.chars.empty()) {
        return;
    }
    line.start_time = line.chars.front().start_time;
    line.end_time = line.chars.back().end_time;
}

std::span<const TimedText> group_timing(const LyricChar& first) {
    if (first.ruby_above.timing.size() > 1) {
        return first.ruby_above.timing;
    }
    if (first.ruby_below.timing.size() > 1) {
        return first.ruby_below.timing;
    }
    return {};
}

} // namespace

PreparedDocument prepare_timeline(
    std::span<const LyricLine> source,
    const EngineConfig& config) {
    PreparedDocument result;
    result.lines.assign(source.begin(), source.end());
    if (result.lines.empty()) {
        return result;
    }

    for (auto& line : result.lines) {
        infer_line_bounds(line);
        line.paging.reset(); // page ownership is rebuilt separately from source lines
    }

    const auto entry_buffer = config.entry_buffer();
    std::size_t paragraph = 0;
    std::size_t line_in_paragraph = 0;
    Seconds paragraph_start = result.lines.front().start_time;

    for (std::size_t i = 0; i < result.lines.size(); ++i) {
        auto& line = result.lines[i];
        if (i > 0 && line.start_time - result.lines[i - 1].end_time
                > entry_buffer + config.exit_buffer) {
            ++paragraph;
            line_in_paragraph = 0;
            paragraph_start = line.start_time;
        }
        line.paragraph = paragraph;
        line.line_in_paragraph = line_in_paragraph++;
        line.paragraph_start_time = paragraph_start;
        line.entry_time = line.start_time - entry_buffer;
        line.walk_done_time = line.end_time;
    }

    // The first two lines of a paragraph enter together in the DOM preview.
    for (auto& line : result.lines) {
        if (line.line_in_paragraph == 1) {
            line.entry_time = line.paragraph_start_time - entry_buffer;
        }
    }

    // Lines i and i+2 share a visual slot.
    for (std::size_t i = 0; i + 2 < result.lines.size(); ++i) {
        auto& current = result.lines[i];
        auto& next_same_slot = result.lines[i + 2];
        if (next_same_slot.paragraph != current.paragraph) {
            continue;
        }
        if (next_same_slot.entry_time > current.end_time + config.exit_buffer) {
            current.walk_done_time = current.end_time + config.exit_buffer;
            next_same_slot.entry_time = current.walk_done_time;
        }
    }

    if (config.indicator.enabled) {
        for (std::size_t i = 0; i + 2 < result.lines.size(); ++i) {
            auto& current = result.lines[i];
            const auto& next_same_slot = result.lines[i + 2];
            if (next_same_slot.paragraph != current.paragraph) {
                continue;
            }
            const auto proposed = current.walk_done_time + kWalkProtect;
            if (next_same_slot.start_time >= proposed + kProtectMinMargin) {
                current.walk_done_time = proposed;
            }
        }
    }

    for (std::size_t i = 0; i < result.lines.size(); ++i) {
        auto& line = result.lines[i];
        line.first_in_paragraph = line.line_in_paragraph <= 1;
        line.last_in_paragraph = i + 1 == result.lines.size()
            || result.lines[i + 1].paragraph != line.paragraph;

        // A waiting line cannot fade in behind a walking predecessor. Protection
        // can outlast the predecessor's display window, but cannot extend it.
        line.slot_available_time = 0.0;
        line.slot_replaced_time = std::numeric_limits<Seconds>::infinity();
        if (line.line_in_paragraph >= 2) {
            auto& previous = result.lines[i - 2];
            const auto release = std::min(previous.walk_done_time, previous.end_time + config.exit_buffer);
            line.slot_available_time = std::max(previous.slot_available_time, release);
            previous.slot_replaced_time = std::max(line.entry_time, line.slot_available_time);
        }
    }
    return result;
}

void prepare_pagination(PreparedDocument& document, const EngineConfig& config) {
    document.page_frames.clear();
    if (document.pages.empty()) return;

    const auto page_split = [](const LyricPage& page) -> std::size_t {
        if (page.overflow && (page.lines.size() == 2 || page.single_top)) return 3;
        return page.lines.size() == 1 ? 4 : page.lines.size() == 4 ? 2 : 3;
    };
    // Only consecutive pages in the same paragraph share a transition split.
    const auto transition_split = [&](const LyricPage* from, const LyricPage* to)
            -> std::optional<std::size_t> {
        if (!from || !to || from->lines.empty() || to->lines.empty()
                || document.lines[from->lines.back()].paragraph != document.lines[to->lines.front()].paragraph) {
            return std::nullopt;
        }
        if (from->lines.size() < 4 && to->lines.size() == 4) return 3;
        return page_split(*to);
    };
    const auto partition = [&](const LyricPage& page, std::size_t split) {
        std::array<std::vector<std::size_t>, 2> parts;
        for (const auto index : page.lines) {
            parts[document.lines[index].paging->placement.display_row < split ? 0 : 1]
                .push_back(index);
        }
        return parts;
    };

    using GroupId = std::size_t;
    struct Group {
        std::vector<std::size_t> lines;
        Seconds end{};
        Seconds exit{};
        bool replaced{};
    };
    // Sole mutable group storage. Row occupancy and blockers contain IDs only.
    std::vector<Group> groups;
    std::vector<GroupId> line_groups(document.lines.size(), no_lyric_line);
    for (std::size_t i = 0; i < document.pages.size(); ++i) {
        const auto& page = document.pages[i];
        const auto* next = i + 1 < document.pages.size() ? &document.pages[i + 1] : nullptr;
        const auto split = transition_split(&page, next).value_or(page_split(page));
        for (auto& members : partition(page, split)) {
            if (members.empty()) continue;
            auto end = -std::numeric_limits<Seconds>::infinity();
            bool fade_out = false;
            for (const auto index : members) {
                end = std::max(end, document.lines[index].end_time);
                fade_out = fade_out || document.lines[index].last_in_paragraph;
            }
            const auto id = groups.size();
            for (const auto index : members) {
                line_groups[index] = id;
                auto& paging = *document.lines[index].paging;
                paging.display_end_time = end + config.exit_buffer;
                paging.group_end_time = end;
                paging.fade_out_paragraph = fade_out;
            }
            groups.push_back({std::move(members), end, end + config.exit_buffer, false});
        }
    }

    std::array<GroupId, 4> available{};
    for (std::size_t page_index = 0; page_index < document.pages.size(); ++page_index) {
        const auto& page = document.pages[page_index];
        const auto* previous = page_index ? &document.pages[page_index - 1] : nullptr;
        const auto transition = transition_split(previous, &page);
        if (!transition) available.fill(no_lyric_line);
        const auto split = transition.value_or(page_split(page));
        const auto incoming = partition(page, split);
        std::array<Seconds, 2> entries{};
        std::optional<Seconds> previous_entry;
        for (std::size_t part = 0; part < incoming.size(); ++part) {
            const auto& members = incoming[part];
            if (members.empty()) continue;
            const auto& first = document.lines[members.front()];
            auto first_start = first.start_time;
            for (const auto index : members) first_start = std::min(first_start, document.lines[index].start_time);
            const bool head = first.paging->placement.display_row < split;
            // Deduplicate by ID, preserving the first encounter in row order.
            std::array<GroupId, 4> blockers{};
            std::size_t blocker_count = 0;
            for (auto row = head ? 0U : split; row < (head ? split : 4U); ++row) {
                const auto id = available[row];
                if (id != no_lyric_line && std::find(blockers.begin(),
                        blockers.begin() + blocker_count, id) == blockers.begin() + blocker_count) {
                    blockers[blocker_count++] = id;
                }
            }
            auto desired = first_start - config.entry_buffer();
            Seconds release = -1.0;
            for (std::size_t b = 0; b < blocker_count; ++b) {
                const auto& group = groups[blockers[b]];
                const bool same_paragraph = document.lines[group.lines.back()].paragraph == first.paragraph;
                if (group.replaced || !same_paragraph) {
                    release = std::max(release, group.exit);
                    continue;
                }
                auto ready = group.end;
                if (desired > group.end + config.exit_buffer) {
                    ready = group.end + config.exit_buffer;
                    desired = ready;
                }
                if (config.indicator.enabled && first_start >= ready + kWalkProtect + kProtectMinMargin) {
                    ready = std::min(group.end + config.exit_buffer, ready + kWalkProtect);
                }
                release = std::max(release, ready);
            }
            auto entry = std::max({Seconds{0.0}, desired, release});
            if (previous_entry && release < *previous_entry) entry = *previous_entry;
            entries[part] = entry;
            previous_entry = entry;
            for (std::size_t b = 0; b < blocker_count; ++b) {
                auto& group = groups[blockers[b]];
                if (group.replaced) continue;
                group.exit = std::min(group.exit, entry);
                group.replaced = true;
                for (const auto index : group.lines) document.lines[index].paging->display_end_time = group.exit;
            }
        }
        for (std::size_t part = 0; part < incoming.size(); ++part) {
            for (const auto index : incoming[part]) document.lines[index].entry_time = entries[part];
        }
        // Only publish occupancy after both incoming groups have been prepared.
        for (const auto index : page.lines) {
            available[document.lines[index].paging->placement.display_row] = line_groups[index];
        }
    }

    std::vector<std::size_t> paragraph_heads(document.lines.back().paragraph + 1, no_lyric_line);
    for (const auto& line : document.lines) {
        if (line.line_in_paragraph == 0) paragraph_heads[line.paragraph] = line.paging->page_index;
    }
    for (auto& line : document.lines) {
        line.paging->fade_in_paragraph = line.paging->page_index == paragraph_heads[line.paragraph];
    }

    struct Event { Seconds time; bool enter; std::size_t line; };
    std::vector<Event> events;
    events.reserve(document.lines.size() * 2);
    for (std::size_t i = 0; i < document.lines.size(); ++i) {
        const auto& line = document.lines[i];
        if (line.paging->display_end_time <= line.entry_time) continue;
        events.push_back({line.entry_time, true, i});
        events.push_back({line.paging->display_end_time, false, i});
    }
    // Exact Seconds, exit before enter; equal-time/equal-type events retain
    // lyric insertion order, just like Player's stable Array.sort.
    std::stable_sort(events.begin(), events.end(), [](const Event& a, const Event& b) {
        return a.time == b.time ? a.enter < b.enter : a.time < b.time;
    });
    std::array<std::size_t, 4> rows;
    rows.fill(no_lyric_line);
    document.page_frames.reserve(events.size());
    for (std::size_t i = 0; i < events.size();) {
        const auto time = events[i].time;
        do {
            const auto& event = events[i++];
            auto& row = rows[document.lines[event.line].paging->placement.display_row];
            if (event.enter) row = event.line;
            else if (row == event.line) row = no_lyric_line;
        } while (i < events.size() && events[i].time == time);
        PagedFrame frame;
        frame.time = time;
        std::size_t visible = 0;
        for (const auto index : rows) {
            if (index != no_lyric_line) frame.lines[visible++] = index;
        }
        document.page_frames.push_back(frame);
    }
}

float line_layout_y(const LineState& state, std::size_t legacy_slot,
        float line1_y, float line2_y) noexcept {
    if (!state.placement) return legacy_slot == 0 ? line1_y : line2_y;
    return line2_y - (3.0F - state.placement->display_row) * (line2_y - line1_y);
}

float line_layout_x(const LineState& state, std::size_t legacy_slot,
        float line1_x, float line2_right, float line_width) noexcept {
    const auto alignment = state.placement ? state.placement->alignment
        : legacy_slot == 0 ? LineAlignment::left : LineAlignment::right;
    switch (alignment) {
    case LineAlignment::left: return line1_x;
    case LineAlignment::right: return 1280.0F - line2_right - line_width;
    case LineAlignment::center: return (1280.0F - line_width) * 0.5F;
    }
    return line1_x;
}

double temporal_progress(
    Seconds time,
    Seconds start_time,
    Seconds end_time) noexcept {
    if (time < start_time) {
        return 0.0;
    }
    if (time >= end_time) {
        return 1.0;
    }
    const auto duration = end_time - start_time;
    if (!(duration > 0.0) || !std::isfinite(duration)) {
        return 1.0;
    }
    return clamp01((time - start_time) / duration);
}

double grouped_character_progress(
    std::span<const LyricChar> group_chars,
    std::span<const TimedText> ruby_timing,
    std::size_t character_index,
    Seconds time) noexcept {
    const auto character_count = group_chars.size();
    const auto syllable_count = ruby_timing.size();
    if (character_count == 0 || syllable_count == 0
            || character_index >= character_count) {
        return 0.0;
    }

    const auto group_start = group_chars.front().start_time;
    const auto group_end = group_chars.back().end_time;
    const auto group_span = group_end - group_start;

    std::size_t segment = 0;
    for (std::size_t i = 0; i < syllable_count; ++i) {
        const auto segment_start = group_start + ruby_timing[i].offset;
        const auto segment_end = i + 1 < syllable_count
            ? group_start + (ruby_timing[i + 1].offset != 0.0
                ? ruby_timing[i + 1].offset
                : group_span * static_cast<double>(i + 1) / static_cast<double>(syllable_count))
            : group_end;
        if (time >= segment_start && time < segment_end) {
            segment = i;
            break;
        }
        if (i + 1 == syllable_count && time >= segment_end) {
            segment = i;
        }
    }

    const auto segment_start = group_start + ruby_timing[segment].offset;
    const auto segment_end = segment + 1 < syllable_count
        ? group_start + (ruby_timing[segment + 1].offset != 0.0
            ? ruby_timing[segment + 1].offset
            : group_span * static_cast<double>(segment + 1) / static_cast<double>(syllable_count))
        : group_end;

    double segment_progress = 0.0;
    if (time >= group_end) {
        segment_progress = 1.0;
    } else if (time >= group_start) {
        segment_progress = temporal_progress(time, segment_start, segment_end);
    }

    const auto global = (static_cast<double>(segment) + segment_progress)
        / static_cast<double>(syllable_count)
        * static_cast<double>(character_count);
    return clamp01(global - static_cast<double>(character_index));
}

double line_opacity(
    const LyricLine& line,
    Seconds time,
    const EngineConfig& config) noexcept {
    if (config.fade_mode == FadeMode::disabled) {
        return 1.0;
    }

    const auto duration = config.fade_duration > 0.0
        ? config.fade_duration
        : Seconds{0.666};
    const auto& page = line.paging;
    const auto entry = page ? line.entry_time : std::max(line.entry_time, line.slot_available_time);
    const auto end = page ? page->group_end_time : line.end_time;
    const auto exit = page ? page->display_end_time
        : std::min(line.end_time + config.exit_buffer, line.slot_replaced_time);
    const bool fade_in = config.fade_mode == FadeMode::every_line
        || (page ? page->fade_in_paragraph : line.first_in_paragraph);
    const bool fade_out = config.fade_mode == FadeMode::every_line
        || (page ? page->fade_out_paragraph : line.last_in_paragraph);
    double opacity = 1.0;
    if (fade_in && time < entry + duration) {
        opacity = std::max(0.0, (time - entry) / duration);
    }
    const auto out_duration = std::min(duration, exit - end);
    if (fade_out && out_duration > 0.0 && time > exit - out_duration) {
        opacity = std::min(opacity, std::max(0.0, (exit - time) / out_duration));
    }
    return clamp01(opacity);
}

std::array<double, 4> indicator_opacities(
    const LyricLine& line,
    Seconds time,
    const EngineConfig& config) noexcept {
    std::array<double, 4> logical{1.0, 1.0, 1.0, 1.0};
    if (!config.indicator.enabled || !line.first_in_paragraph
            || line.line_in_paragraph != 0) {
        return {0.0, 0.0, 0.0, 0.0};
    }

    const auto duration = config.indicator.duration > 0.0
        ? config.indicator.duration
        : Seconds{4.0};
    const auto quarter = duration / 4.0;
    const auto fade_ratio = clamp01(config.indicator.fade_ratio);
    for (std::size_t dot = 0; dot < logical.size(); ++dot) {
        const auto disappear_at = line.start_time - duration
            + static_cast<double>(dot + 1) * quarter;
        const auto fade_start = disappear_at - quarter;
        const auto fade_duration = quarter * fade_ratio;
        const auto fade_end = fade_start + fade_duration;
        if (time >= fade_end) {
            logical[dot] = 0.0;
        } else if (time > fade_start && fade_duration > 0.0) {
            logical[dot] = clamp01((fade_end - time) / fade_duration);
        }
    }
    return {logical[3], logical[2], logical[1], logical[0]};
}

FrameState evaluate_frame(
    const PreparedDocument& document,
    Seconds time,
    const EngineConfig& config) {
    FrameState frame;
    frame.time = time;

    std::array<std::size_t, 4> selected;
    selected.fill(no_lyric_line);
    std::array<std::size_t, 2> selected_paragraph{
        std::numeric_limits<std::size_t>::max(),
        std::numeric_limits<std::size_t>::max()};
    std::array<bool, 2> walking{};

    if (!document.pages.empty()) {
        const auto found = std::upper_bound(document.page_frames.begin(), document.page_frames.end(), time,
            [](Seconds value, const PagedFrame& frame) { return value < frame.time; });
        if (found != document.page_frames.begin()) selected = std::prev(found)->lines;
    } else {
        for (std::size_t i = 0; i < document.lines.size(); ++i) {
            const auto& line = document.lines[i];
            const bool in_window = time >= line.entry_time
                && time <= line.end_time + config.exit_buffer;
            if (!in_window) {
                continue;
            }
            const auto slot = line.line_in_paragraph % 2;
            if (line.paragraph != selected_paragraph[slot]) {
                selected[slot] = i;
                selected_paragraph[slot] = line.paragraph;
                walking[slot] = time < line.walk_done_time;
            } else if (!walking[slot]) {
                selected[slot] = i;
                walking[slot] = time < line.walk_done_time;
            }
        }
    }

    for (std::size_t slot = 0; slot < selected.size(); ++slot) {
        if (selected[slot] == std::numeric_limits<std::size_t>::max()) {
            continue;
        }
        frame.has_line[slot] = true;
        auto& state = frame.slots[slot];
        state.source_line = selected[slot];
        const auto& line = document.lines[selected[slot]];
        if (line.paging) state.placement = line.paging->placement;
        state.opacity = line_opacity(line, time, config);
        state.indicator_visible = config.indicator.enabled
            && line.first_in_paragraph && line.line_in_paragraph == 0;
        state.indicator_opacity = indicator_opacities(line, time, config);
        state.chars.reserve(line.chars.size());

        for (std::size_t i = 0; i < line.chars.size();) {
            const auto& character = line.chars[i];
            const auto span = std::max<std::size_t>(1, character.ruby_span);
            const auto safe_span = std::min(span, line.chars.size() - i);
            const auto timing = group_timing(character);
            if (!timing.empty()) {
                const auto group = std::span<const LyricChar>{line.chars}.subspan(i, safe_span);
                for (std::size_t j = 0; j < safe_span; ++j) {
                    state.chars.push_back({i + j,
                        grouped_character_progress(group, timing, j, time)});
                }
            } else {
                for (std::size_t j = 0; j < safe_span; ++j) {
                    const auto& item = line.chars[i + j];
                    state.chars.push_back({i + j, temporal_progress(
                        time, item.start_time, item.end_time)});
                }
            }
            i += safe_span;
        }
    }
    return frame;
}

} // namespace kirakara::show
