#include "kirakara/show/timeline.hpp"
#include "kirakara/show/lrc_parser.hpp"

#include <cmath>
#include <algorithm>
#include <cstdlib>
#include <iostream>
#include <ranges>
#include <string_view>
#include <vector>

using namespace kirakara::show;

namespace {

void expect(bool condition, std::string_view message) {
    if (!condition) {
        std::cerr << "FAIL: " << message << '\n';
        std::exit(EXIT_FAILURE);
    }
}

void expect_near(double actual, double expected, std::string_view message) {
    expect(std::abs(actual - expected) < 1.0e-9, message);
}

LyricLine line(double start, double end, std::string text = "字") {
    LyricLine result;
    result.chars.push_back({std::move(text), start, end});
    result.start_time = start;
    result.end_time = end;
    return result;
}

void temporal_progress_matches_dom() {
    expect_near(temporal_progress(0.0, 1.0, 2.0), 0.0, "before char");
    expect_near(temporal_progress(1.5, 1.0, 2.0), 0.5, "inside char");
    expect_near(temporal_progress(2.0, 1.0, 2.0), 1.0, "after char");
}

void first_pair_enters_together() {
    EngineConfig config;
    config.indicator.enabled = false;
    const std::vector<LyricLine> input{line(10.0, 11.0), line(12.0, 13.0)};
    const auto doc = prepare_timeline(input, config);
    expect_near(doc.lines[0].entry_time, 8.0, "first entry");
    expect_near(doc.lines[1].entry_time, 8.0, "paired entry");
    expect(doc.lines[0].first_in_paragraph, "first slot is paragraph edge");
    expect(doc.lines[1].first_in_paragraph, "second slot is paragraph edge");
}

void slot_replacement_matches_dom() {
    EngineConfig config;
    config.indicator.enabled = false;
    const std::vector<LyricLine> input{
        line(1.0, 2.0, "A"), line(1.2, 2.2, "B"), line(2.1, 3.0, "C")};
    const auto doc = prepare_timeline(input, config);
    const auto early = evaluate_frame(doc, 1.5, config);
    expect(early.has_line[0] && early.slots[0].source_line == 0, "old slot line");
    const auto later = evaluate_frame(doc, 2.15, config);
    expect(later.has_line[0] && later.slots[0].source_line == 2, "new slot line");
}

void grouped_timing_drives_base_characters() {
    std::vector<LyricChar> chars{
        {.text = "今", .start_time = 0.0, .end_time = 1.0},
        {.text = "日", .start_time = 1.0, .end_time = 2.0},
    };
    const std::vector<TimedText> ruby{{"きょ", 0.0}, {"う", 1.0}};
    expect_near(grouped_character_progress(chars, ruby, 0, 0.5), 0.5,
        "first base char follows first ruby segment");
    expect_near(grouped_character_progress(chars, ruby, 1, 0.5), 0.0,
        "second base char not started");
    expect_near(grouped_character_progress(chars, ruby, 1, 1.5), 0.5,
        "second base char follows second ruby segment");
}

void fades_and_indicator_match_dom_formulas() {
    EngineConfig config;
    config.indicator.duration = 4.0;
    config.indicator.fade_ratio = 1.0F;
    LyricLine value = line(10.0, 12.0);
    value.entry_time = 5.0;
    value.first_in_paragraph = true;
    value.last_in_paragraph = true;
    value.line_in_paragraph = 0;
    expect_near(line_opacity(value, 5.0 + config.fade_duration / 2.0, config), 0.5, "fade in");
    const auto dots = indicator_opacities(value, 6.5, config);
    expect_near(dots[3], 0.5, "DOM rightmost first dot fading");
    expect_near(dots[0], 1.0, "DOM leftmost last dot untouched");
}

void parser_reads_demo_syntax() {
    const auto parsed = parse_lrc(
        "@ruby=今日,きょ[00:01:00]う\n"
        "【@A+B】[00:10:00]{今日|きょ[00:11:00]う>today}[00:12:00]！[00:13:00]\n");
    expect(parsed.document.lines.size() == 1, "one parsed line");
    const auto& chars = parsed.document.lines.front().chars;
    expect(chars.size() == 3, "UTF-8 base characters expanded");
    expect(chars[0].ruby_span == 2, "inline ruby span");
    expect(chars[0].ruby_above.text == "きょう", "upper ruby text");
    expect(chars[0].ruby_below.text == "today", "lower ruby text");
    expect(chars[0].roles.size() == 2 && chars[1].roles.size() == 2,
        "combined role inherited");
    expect_near(chars[0].start_time, 10.0, "first base start");
    expect_near(chars[1].end_time, 12.0, "second base end");
}

void parser_ignores_inline_ruby_base_time_tags() {
    const auto parsed = parse_lrc(
        "[02:46:03]{\xE8\xB2\xB4[02:46:68]\xE6\x96\xB9|"
        "[02:46:03]\xE3\x81\x82[02:46:36]\xE3\x81\xAA[02:46:68]\xE3\x81\x9F>"
        "[02:46:03]a[02:46:36]na[02:46:68]ta}[02:47:29]\n");
    expect(parsed.document.lines.size() == 1, "inline ruby base tag line parsed");
    const auto& chars = parsed.document.lines.front().chars;
    expect(chars.size() == 2, "base time tags are not lyric characters");
    expect(chars[0].text == "\xE8\xB2\xB4", "first base character preserved");
    expect(chars[1].text == "\xE6\x96\xB9", "second base character preserved");
    expect(chars[0].ruby_span == 2, "ruby span ignores base time tags");
    expect(chars[0].ruby_above.text
            == "\xE3\x81\x82\xE3\x81\xAA\xE3\x81\x9F", "upper ruby text stripped");
    expect(chars[0].ruby_below.text == "anata", "lower ruby text stripped");
    expect_near(chars[0].start_time, 166.03, "group start follows ruby timestamp");
    expect_near(chars[0].end_time, 166.66, "base tag does not split main timing");
    expect_near(chars[1].start_time, 166.66, "second base char is evenly segmented");
    expect_near(chars[1].end_time, 167.29, "group end follows outer tag");
    expect(chars[0].ruby_above.timing.size() == 3, "upper ruby timing preserved");
    expect_near(chars[0].ruby_above.timing[2].offset, 0.65,
        "upper ruby absolute tag becomes offset");
}

void parser_reads_real_world_character_timestamps() {
    EngineConfig config;
    config.indicator.enabled = false;
    const auto parsed = parse_lrc(
        "[00:00:17]あ[00:00:27]あ[00:00:38]待[00:00:49]\n", config);
    expect(parsed.document.lines.size() == 1, "real line parsed");
    const auto& chars = parsed.document.lines.front().chars;
    expect(chars.size() == 3, "real line char count");
    expect_near(chars[0].start_time, 0.17, "centisecond timestamp");
    expect_near(chars[2].end_time, 0.49, "explicit final timestamp");
}

void untimed_reference_transfers_segmentation_and_ruby() {
    EngineConfig config;
    config.indicator.enabled = false;
    auto parsed = parse_lrc(
        "[00:01:00]た[00:02:00]だ[00:03:00]　[00:04:00]静[00:05:00]か[00:06:00]に[00:07:00]\n",
        config);
    const auto merged = apply_lyric_reference(parsed.document,
        "ただ　{静|しず}かに\n");
    expect(merged.matched_lines == 1, "reference line matched ignoring spaces");
    expect(merged.attached_groups == 1, "reference ruby group attached");
    const auto& chars = parsed.document.lines.front().chars;
    expect(chars[3].text == "静", "reference mapped to original timed index");
    expect(chars[3].ruby_span == 1, "reference span preserved");
    expect(chars[3].ruby_above.text == "しず", "reference reading transferred");
    expect_near(chars[3].start_time, 4.0, "reference never changes timing");
}

void reference_segment_and_midline_roles_match_dom_parser() {
    EngineConfig config;
    config.indicator.enabled = false;
    const auto parsed = parse_lrc(
        "【@上+菜】[01:31:40]ル[01:31:54]ビィ[01:31:77]ちゃん！[01:32:39]　"
        "【@黑】[01:32:55]はい！[01:33:42]\n", config);
    expect(parsed.document.lines.size() == 1, "reference segmented line parsed");
    const auto& chars = parsed.document.lines.front().chars;
    expect(chars[0].roles.size() == 2 && chars[0].role_explicit,
        "combined role starts line");
    expect(chars[1].text == "ビ" && chars[2].text == "ィ",
        "multi-character segment splits to Unicode characters");
    expect_near(chars[1].start_time, 91.54, "segment first half start");
    expect_near(chars[1].end_time, 91.655, "segment first half end");
    expect_near(chars[2].end_time, 91.77, "segment second half end");
    const auto black = std::ranges::find_if(chars, [](const auto& character) {
        return character.role_explicit && character.roles.size() == 1
            && character.roles.front() == "黑";
    });
    expect(black != chars.end() && black->text == "は",
        "mid-line role switch attaches to first following character");
}

void ascii_brackets_never_define_roles() {
    EngineConfig config;
    config.indicator.enabled = false;
    const auto parsed = parse_lrc(
        "[A+B][00:01:00]歌[00:02:00]\n"
        "【A+B】[00:03:00]声[00:04:00]\n"
        "【@A+B】[00:05:00]和[00:06:00]\n", config);
    expect(parsed.document.lines.size() == 3,
        "bracket role guard parsed three lines");

    const auto& bracket_chars = parsed.document.lines[0].chars;
    expect(!bracket_chars.empty(), "ascii bracket line has characters");
    expect(bracket_chars.front().roles.empty(),
        "ascii [A+B] is literal text, not a role marker");
    bool has_literal_bracket = false;
    for (const auto& character : bracket_chars) {
        if (character.text == "[" || character.text == "A"
                || character.text == "+") {
            has_literal_bracket = true;
            break;
        }
    }
    expect(has_literal_bracket, "ascii bracket marker remains lyric text");

    const auto& role_chars = parsed.document.lines[1].chars;
    expect(!role_chars.empty(), "fullwidth plain bracket line has characters");
    expect(role_chars.front().roles.empty(),
        "plain fullwidth 【A+B】 is literal text, not a role marker");

    const auto& at_role_chars = parsed.document.lines[2].chars;
    expect(!at_role_chars.empty(), "fullwidth @ bracket line has characters");
    expect(at_role_chars.front().roles.size() == 2
            && at_role_chars.front().roles[0] == "A"
            && at_role_chars.front().roles[1] == "B",
        "fullwidth 【@A+B】 defines two roles");
}

void role_tag_edge_cases_match_dom_parser() {
    EngineConfig config;
    config.indicator.enabled = false;
    // 极端：【@@A+@B】 → @A 与 @B 是独立角色（@ 属于角色名，不触发嵌套）
    const auto extreme = parse_lrc(
        "【@@A+@B】[00:01:00]今[00:02:00]\n", config);
    expect(extreme.document.lines.size() == 1, "extreme role line parsed");
    const auto& extreme_chars = extreme.document.lines.front().chars;
    expect(extreme_chars.front().roles.size() == 2
            && extreme_chars.front().roles[0] == "@A"
            && extreme_chars.front().roles[1] == "@B",
        "【@@A+@B】 yields independent @A/@B roles");

    // 转义：\【@111】 → 字面文本【@111】，不触发角色
    const auto escaped = parse_lrc(
        "\\\xE3\x80\x90@111\xE3\x80\x91[00:03:00]\xE6\xAD\x8C[00:04:00]\n",
        config);
    expect(escaped.document.lines.size() == 1, "escaped role line parsed");
    const auto& escaped_chars = escaped.document.lines.front().chars;
    expect(escaped_chars.front().text == "\xE3\x80\x90",
        "escaped bracket is literal 【");
    expect(escaped_chars.front().roles.empty(),
        "escaped 【@111】 never defines roles");
    std::string escaped_plain;
    for (const auto& character : escaped_chars) escaped_plain += character.text;
    expect(escaped_plain == "\xE3\x80\x90@111\xE3\x80\x91\xE6\xAD\x8C",
        "escaped marker stays as literal text 【@111】歌");

    // 空角色标签：【@】 是非法格式 → 不解析，原样渲染输出（跟随 DOM 解析器）
    const auto bare_role = parse_lrc(
        "【@】[00:05:00]\xE5\xA3\xB0[00:06:00]\n", config);
    expect(bare_role.document.lines.size() == 1, "bare role line parsed");
    const auto& bare_chars = bare_role.document.lines.front().chars;
    expect(!bare_chars.empty() && bare_chars.front().roles.empty(),
        "bare 【@】 is literal, never defines roles");
    std::string bare_plain;
    for (const auto& character : bare_chars) bare_plain += character.text;
    expect(bare_plain == "\xE3\x80\x90@\xE3\x80\x91\xE5\xA3\xB0",
        "bare 【@】 renders as literal text 【@】声");

    // 有 + 但无角色名：【@+】 是非法格式 → 不解析，原样渲染输出（跟随 DOM）
    const auto plus_role = parse_lrc(
        "【@+】[00:07:00]\xE5\x92\x8C[00:08:00]\n", config);
    expect(plus_role.document.lines.size() == 1, "plus role line parsed");
    const auto& plus_chars = plus_role.document.lines[0].chars;
    expect(!plus_chars.empty() && plus_chars.front().roles.empty(),
        "bare 【@+】 is literal, never defines roles");
    std::string plus_plain;
    for (const auto& character : plus_chars) plus_plain += character.text;
    expect(plus_plain == "\xE3\x80\x90@+\xE3\x80\x91\xE5\x92\x8C",
        "bare 【@+】 renders as literal text 【@+】和");

    // 一端有角色名仍合法：【@A+】 → 角色 A；【@+B】 → 角色 B
    const auto edge_left = parse_lrc(
        "【@A+】[00:09:00]\xE7\xA9\xBA[00:10:00]\n", config);
    const auto& edge_left_chars = edge_left.document.lines[0].chars;
    expect(edge_left_chars.front().roles.size() == 1
            && edge_left_chars.front().roles[0] == "A",
        "trailing + 【@A+】 keeps role A");
    const auto edge_right = parse_lrc(
        "【@+B】[00:11:00]\xE9\x96\x93[00:12:00]\n", config);
    const auto& edge_right_chars = edge_right.document.lines[0].chars;
    expect(edge_right_chars.front().roles.size() == 1
            && edge_right_chars.front().roles[0] == "B",
        "leading + 【@+B】 keeps role B");
}

void parser_maps_explicit_pages_and_logical_sources() {
    EngineConfig config;
    config.indicator.enabled = false;
    const auto parsed = parse_lrc(
        "\n  【>LRC】  \n\n@Ruby=字,じ\nnot a timed lyric\n"
        "[00:10:00]字[00:11:00]\n\n[00:12:00]B[00:13:00]\n"
        "[00:14:00]C[00:15:00]\n【>R】\n[00:16:00]D[00:17:00]\n", config);
    const auto& doc = parsed.document;
    expect(parsed.warnings.empty() && doc.pages.size() == 2, "logical source mapping ignores empty/unparsed lines");
    expect(doc.lines.size() == 4 && doc.pages[1].lines[0] == 3, "page marker and metadata consume logical indices");
    expect(doc.lines[0].paging->placement.display_row == 1
        && doc.lines[3].paging->placement.display_row == 3, "three/one-line pages are bottom aligned");
    expect(doc.lines[2].paging->placement.alignment == LineAlignment::center
        && doc.lines[3].paging->placement.alignment == LineAlignment::right, "explicit alignment preserved");
    expect(doc.lines[0].chars[0].ruby_above.text == "じ", "dictionary parsing unchanged in paged input");
    expect_near(doc.lines[3].chars[0].start_time, 16.0, "markers do not change lyric timing");
    const auto four = parse_lrc("【>LRLR】\n[00:01:00]A[00:02:00]\n"
        "[00:02:00]B[00:03:00]\n[00:03:00]C[00:04:00]\n[00:04:00]D[00:05:00]", config);
    expect(four.document.lines[0].paging->placement.display_row == 0
        && four.document.lines[3].paging->placement.display_row == 3, "four explicit physical rows");
}

void parser_falls_back_for_invalid_pages() {
    const std::string_view inputs[]{
        "【>LRLRC】\n[00:01:00]A[00:02:00]\n",
        "【>X】\n[00:01:00]A[00:02:00]\n",
        "【>】\n[00:01:00]A[00:02:00]\n",
        "【>LR】\n[00:01:00]A[00:02:00]\n",
        "[00:01:00]A[00:02:00]\n【>L】\n[00:03:00]B[00:04:00]\n"};
    for (const auto input : inputs) {
        const auto parsed = parse_lrc(input);
        expect(parsed.warnings.empty() && !parsed.document.pages.empty(), "invalid sections silently use bottom pairs");
        for (const auto& line : parsed.document.lines) {
            expect(line.paging && line.paging->placement.display_row >= 2, "fallback stays in bottom two rows");
        }
    }
}

void parser_recognizes_only_page_prefixes() {
    EngineConfig config;
    config.indicator.enabled = false;
    const std::string_view heads[]{
        "【>LR】\n[00:10:00]A[00:11:00]",
        "【>LR】[00:10:00]A[00:11:00]",
        "【>LR】 [00:10:00]A[00:11:00]",
        "[00:10:00]【>LR】A[00:11:00]",
        "【@A+B】[00:10:00]【>LR】A[00:11:00]",
        "[00:10:00]【@A+】【>LR】A[00:11:00]",
        "[00:09:00][00:10:00]【>LR】A[00:11:00]",
        "[00:10:00]【>LR】【@A+B】A[00:11:00]"};
    for (const auto head : heads) {
        const auto parsed = parse_lrc(std::string{head}
            + "\n@Ruby=Z,z\n\n[00:12:00]B[00:13:00]\n【>C】[00:14:00]C[00:15:00]", config);
        const auto& doc = parsed.document;
        expect(parsed.warnings.empty() && doc.pages.size() == 2 && doc.lines.size() == 3,
            "standalone/timestamp/role page prefixes share source ownership");
        expect(doc.lines[0].chars.size() == 1 && doc.lines[0].chars[0].text == "A",
            "control marker creates no lyric glyphs");
        expect_near(doc.lines[0].chars[0].start_time, 10, "prefix preserves first character start");
        expect_near(doc.lines[0].chars[0].end_time, 11, "prefix preserves first character end");
        expect(doc.pages[0].lines.size() == 2 && doc.pages[1].lines[0] == 2,
            "same-line lyric is first on the page, metadata does not consume a lyric");
        if (head.find("【@A+B】") != std::string_view::npos) {
            expect(doc.lines[0].chars[0].roles == std::vector<std::string>{"A", "B"}
                && doc.lines[1].chars[0].roles == doc.lines[0].chars[0].roles,
                "role order and inheritance survive marker removal");
        }
    }
    struct Literal { std::string_view raw; std::string_view text; };
    const Literal literals[]{
        {"[00:10:00]歌【>LR】詞[00:11:00]", "歌【>LR】詞"},
        {"[00:10:00]歌[00:10:50]【>LR】詞[00:11:00]", "歌【>LR】詞"},
        {"[00:10:00]歌[00:11:00]【>LR】", "歌【>LR】"},
        {"[00:10:00]\\【>LR】A[00:11:00]", "【>LR】A"},
        {"\\【>LR】[00:10:00]A[00:11:00]", "【>LR】A"},
        {"\\\\【>LR】[00:10:00]A[00:11:00]", "\\【>LR】A"},
        {"[00:10:00]【@】【>LR】A[00:11:00]", "【@】【>LR】A"},
        {"[00:10:00]【@+】【>LR】A[00:11:00]", "【@+】【>LR】A"},
        {"[00:10:00]{【>LR】|x}[00:11:00]", "【>LR】"},
        {"[00:10:00]{A|【>LR】}[00:11:00]", "A"},
        {"[00:10:【>LR】00]A[00:11:00]", "[00:10:【>LR】00]A"},
        {"[00:10:00] 【>LR】A[00:11:00]", " 【>LR】A"},
        {"\\【@A】[00:10:00]【>LR】A[00:11:00]", "【@A】【>LR】A"}};
    for (const auto& test : literals) {
        const auto parsed = parse_lrc(test.raw, config);
        expect(parsed.document.pages.empty() && parsed.document.lines.size() == 1,
            "body/escape/ruby/malformed prefixes never enable paging");
        std::string text;
        for (const auto& character : parsed.document.lines[0].chars) text += character.text;
        expect(text == test.text, "literal syntax and unescaping are preserved");
    }
    const auto once = parse_lrc("[00:10:00]【>L】【>R】A[00:11:00]", config);
    expect(once.document.pages.size() == 1 && once.document.lines[0].chars[0].text == "【",
        "only one page control is consumed per logical line");
    for (const auto marker : {"【>X】", "【>LRLRC】", "【>】"}) {
        const auto invalid = parse_lrc(std::string{"[00:10:00]"} + marker + "A[00:11:00]", config);
        expect(invalid.warnings.empty() && invalid.document.pages.size() == 1
            && invalid.document.lines[0].paging->placement.display_row == 2
            && invalid.document.lines[0].chars.size() == 1, "invalid page prefix falls back silently without corrupting lyrics");
    }
}

void parser_local_fallback_preserves_good_pages_and_tail_placement() {
    EngineConfig config;
    config.indicator.enabled = false;
    const auto section = [](std::string_view marker, std::string_view text, int start) {
        std::string raw;
        if (!marker.empty()) raw = std::string{marker} + '\n';
        for (std::size_t i = 0; i < text.size(); ++i) {
            const auto time = start + static_cast<int>(i) * 2;
            raw += "[00:" + std::to_string(time) + ":00]" + text[i]
                + "[00:" + std::to_string(time + 1) + ":00]\n";
        }
        return raw;
    };
    // Encodes physical row plus alignment, not a FrameState container slot.
    const auto check = [&](const std::string& raw, std::initializer_list<std::string_view> positions) {
        const auto parsed = parse_lrc(raw, config);
        const auto& doc = parsed.document;
        expect(parsed.warnings.empty() && doc.lines.size() == positions.size(), "local fallback is silent and loses no lines");
        std::size_t i = 0;
        for (const auto expected : positions) {
            const auto& line = doc.lines[i++];
            expect(line.chars.size() == 1 && line.paging.has_value(), "section lyrics retain one character and prepared placement");
            const auto& p = line.paging->placement;
            const char alignment = p.alignment == LineAlignment::left ? 'L' : p.alignment == LineAlignment::right ? 'R' : 'C';
            expect(p.display_row == expected[0] - '0' && alignment == expected[1], "good pages and fallback tails keep their own placement");
        }
        std::vector<bool> seen(doc.lines.size());
        for (const auto& page : doc.pages) for (const auto index : page.lines) {
            expect(index < seen.size() && !seen[index], "each lyric is owned by exactly one normalized page");
            seen[index] = true;
        }
        expect(std::ranges::all_of(seen, [](bool value) { return value; }), "all source lyrics participate in the shared schedule");
        for (const auto& snapshot : doc.page_frames) {
            bool rows[4]{};
            for (const auto index : snapshot.lines) if (index != no_lyric_line) {
                const auto row = doc.lines[index].paging->placement.display_row;
                expect(!rows[row], "normalized snapshot contains no overlapping physical rows");
                rows[row] = true;
            }
        }
    };
    for (const auto marker : {"【>X】", "【>】", "【>LRLRC】"}) {
        check(section("【>LRC】", "ABC", 1) + section(marker, "DEFG", 7) + section("【>LRLR】", "HIJK", 15),
            {"1L","2R","3C","2L","3R","2L","3R","0L","1R","2L","3R"});
    }
    check(section("【>LRC】", "ABC", 1) + section("【>LRLR】", "DE", 7) + section("【>LRC】", "FGH", 11),
        {"1L","2R","3C","2L","3R","1L","2R","3C"});
    check(section("【>LRLR】", "ABC", 1) + section("【>LR】", "DE", 7), {"2L","3R","3C","2L","3R"});
    check(section("【>LRLR】", "ABC", 1), {"2L","3R","2L"});
    check(section("【>LRLR】", "ABC", 1) + section("【>LR】", "DE", 20), {"2L","3R","2L","2L","3R"});
    check(section("【>LR】", "ABCDE", 1) + section("【>LRLR】", "FGHI", 11),
        {"2L","3R","2L","3R","3C","0L","1R","2L","3R"});
    check(section("【>LR】", "ABCDE", 1), {"2L","3R","2L","3R","2L"});
    check(section("", "ABC", 1) + section("【>LR】", "DE", 7), {"2L","3R","3C","2L","3R"});
    check(section("【>LR】", "AB", 1) + "【>X】\n【>LRLR】\n【>L】\n" + section("【>LRC】", "CDE", 5),
        {"2L","3R","1L","2R","3C"});
    check(section("【>LR】", "AB", 1) + section("", "C", 5) + section("", "D", 20) + section("【>C】", "E", 30),
        {"2L","3R","2L","2L","3C"});
    check(section("【>LR】", "ABC", 1) + "【>X】\n", {"2L","3R","2L"});
    const auto empty = parse_lrc("【>LRLR】\n【>X】\n【>】\n", config);
    expect(empty.warnings.empty() && empty.document.lines.empty() && empty.document.pages.empty(), "empty sections are silent no-ops");
    const auto overlap = parse_lrc("【>LR】\n[00:01:00]A[00:10:00]\n[00:02:00]B[00:10:00]\n"
        "【>X】\n[00:03:00]C[00:04:00]\n【>C】\n[00:04:00]D[00:05:00]", config);
    expect(overlap.warnings.empty() && overlap.document.lines.size() == 4, "overlapping groups remain best-effort without diagnostics");
    expect_near(overlap.document.lines[2].chars[0].start_time, 3, "fallback and overlap never alter character timestamps");
}

void parser_overflow_obeys_explicit_and_temporal_boundaries() {
    EngineConfig config;
    config.indicator.enabled = false;
    const auto explicit_next = parse_lrc("【>LR】\n[00:01:00]A[00:02:00]\n"
        "[00:03:00]B[00:04:00]\n[00:05:00]C[00:06:00]\n"
        "【>L】\n[00:07:00]D[00:08:00]\n", config);
    const auto& tail = *explicit_next.document.lines[2].paging;
    expect(tail.placement.display_row == 3 && tail.placement.alignment == LineAlignment::center,
        "odd overflow before another marker is bottom centered");
    const auto natural_end = parse_lrc("【>L】\n[00:01:00]A[00:02:00]\n"
        "[00:03:00]B[00:04:00]\n[00:20:00]C[00:21:00]\n", config);
    expect(natural_end.document.pages.size() == 3, "temporal paragraph resets overflow pair");
    expect(natural_end.document.lines[1].paging->placement.display_row == 2
        && natural_end.document.lines[2].paging->placement.display_row == 2,
        "temporal/end odd overflow stays in first bottom-pair slot");
    const auto legacy = parse_lrc("[00:01:00]A[00:02:00]\n[00:03:00]B[00:04:00]\n", config);
    expect(legacy.document.pages.empty() && !legacy.document.lines[0].paging, "unmarked input retains legacy document");
}

const LineState* visible_source(const FrameState& frame, std::size_t source) {
    for (std::size_t i = 0; i < frame.slots.size(); ++i) {
        if (frame.has_line[i] && frame.slots[i].source_line == source) return &frame.slots[i];
    }
    return nullptr;
}

void pagination_groups_switch_and_queries_are_stateless() {
    EngineConfig config;
    config.indicator.enabled = false;
    const auto parsed = parse_lrc("【>LRLR】\n[00:10:00]A[00:10:80]\n"
        "[00:11:00]B[00:11:80]\n[00:12:00]C[00:12:80]\n[00:13:00]D[00:13:80]\n"
        "【>LRC】\n[00:14:00]E[00:14:80]\n[00:15:00]F[00:15:80]\n[00:16:00]G[00:16:80]\n"
        "【>LRLR】\n[00:17:00]H[00:17:80]\n[00:18:00]I[00:18:80]\n"
        "[00:19:00]J[00:19:80]\n[00:20:00]K[00:20:80]\n"
        "【>LRLR】\n[00:21:00]L[00:21:80]\n[00:22:00]M[00:22:80]\n"
        "[00:23:00]N[00:23:80]\n[00:24:00]O[00:24:80]\n", config);
    const auto& doc = parsed.document;
    expect(parsed.warnings.empty(), "continuous pagination has no overlaps");
    for (std::size_t i = 0; i < 3; ++i) {
        expect_near(doc.lines[i].paging->display_end_time, doc.lines[4].entry_time, "4->3 top three retire together");
    }
    expect_near(doc.lines[4].entry_time, doc.lines[5].entry_time, "4->3 upper pair enters together");
    expect_near(doc.lines[3].paging->display_end_time, doc.lines[6].entry_time, "4->3 bottom replaces independently");
    expect_near(doc.lines[7].entry_time, doc.lines[9].entry_time, "3->4 enters three plus one");
    expect_near(doc.lines[11].entry_time, doc.lines[12].entry_time, "4->4 upper pair enters together");
    expect_near(doc.lines[13].entry_time, doc.lines[14].entry_time, "4->4 bottom pair enters together");
    expect_near(doc.lines[7].paging->display_end_time, doc.lines[8].paging->display_end_time,
        "shared group state releases both row references");
    const auto handoff = doc.lines[4].entry_time;
    const auto frame = evaluate_frame(doc, handoff, config);
    expect(!visible_source(frame, 0) && !visible_source(frame, 1) && !visible_source(frame, 2)
        && visible_source(frame, 4) && visible_source(frame, 5), "equal-time exits precede enters");
    const auto later = evaluate_frame(doc, 23.0, config);
    expect(visible_source(later, 13), "later snapshot selected");
    const auto again = evaluate_frame(doc, handoff, config);
    for (std::size_t i = 0; i < frame.slots.size(); ++i) {
        expect(again.has_line[i] == frame.has_line[i], "rewind has same occupancy");
        if (frame.has_line[i]) expect(again.slots[i].source_line == frame.slots[i].source_line, "rewind has same sources");
    }
    expect(!std::ranges::any_of(evaluate_frame(doc, 0.0, config).has_line, [](bool b) { return b; }), "replay queries before first entry are empty");
}

void pagination_resets_between_paragraphs_and_expands_a_single_row() {
    EngineConfig config;
    config.indicator.enabled = false;
    const std::string first = "【>LCR】\n[00:01:00]A[00:02:00]\n"
        "[00:02:00]B[00:03:00]\n[00:03:00]C[00:05:00]\n";
    const auto doc = parse_lrc(first + "【>C】\n[00:15:00]D[00:17:00]\n"
        "【>LRLR】\n[00:17:50]E[00:18:00]\n[00:18:00]F[00:18:50]\n"
        "[00:18:50]G[00:19:00]\n[00:19:00]H[00:20:00]\n", config).document;
    expect_near(doc.lines[0].paging->display_end_time, 5.0, "paragraph ends with a two-row upper group");
    expect_near(doc.lines[1].paging->display_end_time, 5.0, "upper pair exits together");
    expect_near(doc.lines[2].paging->display_end_time, 7.0, "bottom row keeps its own tail");
    expect_near(doc.lines[3].entry_time, 13.0, "new paragraph enters independently");

    const auto expanding = evaluate_frame(doc, 15.5, config);
    for (std::size_t row = 0; row < 3; ++row) {
        expect(expanding.has_line[row] && expanding.slots[row].source_line == 4 + row,
            "1->4 fills all three free rows together");
    }
    expect(expanding.has_line[3] && expanding.slots[3].source_line == 3, "old single stays at the bottom");
    const auto handoff = evaluate_frame(doc, 17.0, config);
    expect(visible_source(handoff, 7) && !visible_source(handoff, 3), "fourth row replaces the single");

    const auto joined = parse_lrc(first + "【>C】\n[00:06:00]D[00:07:00]\n", config).document;
    expect_near(joined.lines[0].paging->display_end_time, joined.lines[2].paging->display_end_time,
        "continuous 3->1 still releases all rows together");
}

void legacy_fades_follow_visible_slot_times() {
    EngineConfig config;
    config.indicator.enabled = false;
    config.fade_mode = FadeMode::every_line;
    const auto compare = [&](const std::string& lyrics, double time, std::size_t source,
                             double expected) {
        const auto legacy = parse_lrc(lyrics, config).document;
        const auto paged = parse_lrc("【>LR】\n" + lyrics, config).document;
        const auto a = evaluate_frame(legacy, time, config);
        const auto b = evaluate_frame(paged, time, config);
        const auto* row = visible_source(a, source);
        const auto* reference = visible_source(b, source);
        expect(row && reference && !row->placement, "same source visible in legacy and LR");
        expect_near(row->opacity, expected, "legacy opacity uses actual slot time");
        expect_near(row->opacity, reference->opacity, "legacy fade matches LR fade");
    };

    const std::string short_tail = "[00:01:00]A[00:06:00]\n[00:06:20]B[00:07:00]\n"
        "[00:08:40]C[00:09:00]\n[00:09:00]D[00:10:00]\n";
    compare(short_tail, 0.0, 0, 0.0);
    compare(short_tail, 0.333, 1, 0.5);
    compare(short_tail, 6.0, 0, 1.0);
    compare(short_tail, 6.2, 0, 0.5);
    compare(short_tail, 6.4, 2, 0.0);
    config.fade_mode = FadeMode::paragraph_edges;
    compare(short_tail, 6.2, 0, 1.0);
    compare(short_tail, 6.4, 2, 1.0);
    config.fade_duration = 3.0;
    compare(short_tail, 9.5, 3, 1.0);
    compare(short_tail, 11.0, 3, 0.5);

    config.fade_duration = 0.666;
    config.fade_mode = FadeMode::every_line;
    const std::string fast = "[00:05:00]A[00:06:00]\n[00:06:00]B[00:06:20]\n"
        "[00:06:30]C[00:07:50]\n[00:07:50]D[00:09:00]\n";
    compare(fast, 5.999, 0, 1.0);
    compare(fast, 6.0, 2, 0.0);
    compare(fast, 6.333, 2, 0.5);
    config.indicator.enabled = true;
    const std::string protected_slot = "[00:05:00]A[00:06:00]\n[00:07:00]B[00:08:00]\n"
        "[00:09:60]C[00:10:00]\n[00:10:00]D[00:12:00]\n";
    compare(protected_slot, 6.667, 0, 0.5);
    compare(protected_slot, 7.333, 2, 0.5);
    config.fade_mode = FadeMode::disabled;
    compare(protected_slot, 7.0, 2, 1.0);
}

void pagination_opacity_uses_group_metadata() {
    EngineConfig config;
    config.indicator.enabled = false;
    config.fade_mode = FadeMode::every_line;
    const auto doc = parse_lrc("【>LRLR】\n[00:01:00]A[00:01:50]\n"
        "[00:02:00]B[00:02:50]\n[00:03:00]C[00:03:50]\n[00:04:00]D[00:04:50]\n"
        "【>LRC】\n[00:06:00]E[00:06:50]\n[00:07:00]F[00:07:50]\n[00:08:00]G[00:08:50]\n", config).document;
    const auto half_in = evaluate_frame(doc, config.fade_duration / 2.0, config);
    for (const auto& state : half_in.slots) expect_near(state.opacity, 0.5, "all four rows fade in");
    expect_near(doc.lines[0].paging->group_end_time, 3.5, "group end uses last member, not individual tail");
    expect_near(doc.lines[0].paging->display_end_time, 4.0, "early replacement shortens tail");
    const auto half_out = evaluate_frame(doc, 3.75, config);
    for (std::size_t i = 0; i < 3; ++i) {
        const auto* state = visible_source(half_out, i);
        expect(state != nullptr, "early-sung rows remain visible until group exit");
        expect_near(state->opacity, 0.5, "fade duration limited to actual group tail");
    }
    config.fade_mode = FadeMode::paragraph_edges;
    const auto paragraph = parse_lrc("【>LRLR】\n[00:10:00]A[00:11:00]\n"
        "[00:12:00]B[00:13:00]\n[00:14:00]C[00:15:00]\n[00:16:00]D[00:17:00]\n", config).document;
    for (const auto& line : paragraph.lines) expect(line.paging->fade_in_paragraph, "paragraph fade applies to whole first page");
    const auto faded = evaluate_frame(paragraph, paragraph.lines[0].entry_time + config.fade_duration / 2.0, config);
    for (const auto& state : faded.slots) expect_near(state.opacity, 0.5, "paragraph mode fades more than two rows");
}

void pagination_exact_events_and_explicit_positions() {
    EngineConfig config;
    config.indicator.enabled = false;
    config.normal_entry_buffer = 0;
    config.exit_buffer = 0;
    auto doc = prepare_timeline(std::vector{line(1, 2), line(2.00000001, 3)}, config);
    doc.pages = {{{0}}, {{1}}};
    for (std::size_t i = 0; i < 2; ++i) doc.lines[i].paging = PagedLine{.page_index = i, .placement = {3, LineAlignment::center}};
    prepare_pagination(doc, config);
    const auto gap = evaluate_frame(doc, 2.000000005, config);
    expect(!std::ranges::any_of(gap.has_line, [](bool b) { return b; }), "nearby event times are not epsilon-merged");
    expect(visible_source(evaluate_frame(doc, 2.00000001, config), 1), "exact entry boundary is inclusive");
    for (std::uint8_t row = 0; row < 4; ++row) {
        LineState state;
        state.placement = LinePlacement{row, LineAlignment::left};
        expect_near(line_layout_y(state, 0, 425, 570), 135 + 145 * row, "Y follows explicit physical row");
        expect_near(line_layout_x(state, 1, 128, 128, 400), 128, "explicit L ignores container index");
        state.placement->alignment = LineAlignment::right;
        expect_near(line_layout_x(state, 0, 128, 128, 400), 752, "R is right margin");
        state.placement->alignment = LineAlignment::center;
        expect_near(line_layout_x(state, 1, 128, 128, 400), 440, "C centers layout width");
    }
    config.normal_entry_buffer = 2;
    const auto pair = parse_lrc("【>LR】\n[00:10:00]A[00:11:00]\n[00:12:00]B[00:13:00]", config).document;
    const auto frame = evaluate_frame(pair, 10.0, config);
    expect(frame.has_line[0] && frame.slots[0].placement->display_row == 2
        && frame.has_line[1] && frame.slots[1].placement->display_row == 3,
        "packed two-line page is not legacy slot placement");
}

} // namespace

int main() {
    temporal_progress_matches_dom();
    first_pair_enters_together();
    slot_replacement_matches_dom();
    grouped_timing_drives_base_characters();
    fades_and_indicator_match_dom_formulas();
    parser_reads_demo_syntax();
    parser_ignores_inline_ruby_base_time_tags();
    parser_reads_real_world_character_timestamps();
    untimed_reference_transfers_segmentation_and_ruby();
    reference_segment_and_midline_roles_match_dom_parser();
    ascii_brackets_never_define_roles();
    role_tag_edge_cases_match_dom_parser();
    parser_maps_explicit_pages_and_logical_sources();
    parser_falls_back_for_invalid_pages();
    parser_recognizes_only_page_prefixes();
    parser_local_fallback_preserves_good_pages_and_tail_placement();
    parser_overflow_obeys_explicit_and_temporal_boundaries();
    pagination_groups_switch_and_queries_are_stateless();
    pagination_resets_between_paragraphs_and_expands_a_single_row();
    legacy_fades_follow_visible_slot_times();
    pagination_opacity_uses_group_metadata();
    pagination_exact_events_and_explicit_positions();
    std::cout << "All Kirakara Show timeline tests passed.\n";
}
