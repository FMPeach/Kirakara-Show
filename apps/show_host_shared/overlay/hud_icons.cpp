#include "hud_icons.hpp"
#include "skia_hud_svg_data.h"

#include <include/core/SkPaint.h>
#include <include/core/SkPathBuilder.h>
#include <include/core/SkRRect.h>
#include <include/core/SkRect.h>
#include <include/utils/SkParsePath.h>

#include <array>
#include <cctype>
#include <concepts>
#include <cstdlib>
#include <optional>
#include <string>
#include <string_view>

namespace kirakara::show::host::detail {
namespace {

constexpr std::array<const char*, static_cast<std::size_t>(HudIcon::count)> kSvgSources{
    kHudWifiSvg,
    kHudPhoneSvg,
    kHudEthernetSvg,
    kHudPlaySvg,
    kHudPauseSvg,
    kHudReplaySvg,
    kHudSkipSvg,
    kHudVocalSvg,
    kHudAccompanimentSvg,
    kHudVolumeUpSvg,
    kHudVolumeDownSvg,
};

bool parse_svg_path(const std::string& data, SkPath& out_path) {
    if constexpr (requires {
            { SkParsePath::FromSVGString(data.c_str()) } -> std::same_as<std::optional<SkPath>>;
        }) {
        auto parsed = SkParsePath::FromSVGString(data.c_str());
        if (!parsed.has_value()) return false;
        out_path = std::move(*parsed);
        return true;
    } else {
        return SkParsePath::FromSVGString(data.c_str(), &out_path);
    }
}

std::optional<std::string_view> extract_attribute(std::string_view tag, std::string_view name) {
    std::size_t pos = 0;
    while (pos < tag.size()) {
        const auto found = tag.find(name, pos);
        if (found == std::string_view::npos) return std::nullopt;
        const bool boundary_before = found == 0
            || std::isspace(static_cast<unsigned char>(tag[found - 1])) != 0
            || tag[found - 1] == '<';
        std::size_t cursor = found + name.size();
        while (cursor < tag.size() && std::isspace(static_cast<unsigned char>(tag[cursor])) != 0) {
            ++cursor;
        }
        if (boundary_before && cursor < tag.size() && tag[cursor] == '=') {
            ++cursor;
            while (cursor < tag.size() && std::isspace(static_cast<unsigned char>(tag[cursor])) != 0) {
                ++cursor;
            }
            if (cursor < tag.size() && (tag[cursor] == '"' || tag[cursor] == '\'')) {
                const char quote = tag[cursor++];
                const auto end = tag.find(quote, cursor);
                if (end != std::string_view::npos) {
                    return tag.substr(cursor, end - cursor);
                }
            }
        }
        pos = found + name.size();
    }
    return std::nullopt;
}

float parse_float_attr(std::string_view tag, std::string_view name, float fallback) {
    const auto attr = extract_attribute(tag, name);
    if (!attr || attr->empty()) return fallback;
    std::string buffer{*attr};
    char* end = nullptr;
    const float value = std::strtof(buffer.c_str(), &end);
    return end != buffer.c_str() ? value : fallback;
}

SkColor parse_hex_color(std::string_view value, SkColor fallback) {
    if (value.size() != 7 || value[0] != '#') return fallback;
    std::string hex{value.substr(1)};
    char* end = nullptr;
    const unsigned long rgb = std::strtoul(hex.c_str(), &end, 16);
    if (end != hex.c_str() + 6) return fallback;
    return SkColorSetARGB(
        0xFF,
        static_cast<U8CPU>((rgb >> 16U) & 0xFFU),
        static_cast<U8CPU>((rgb >> 8U) & 0xFFU),
        static_cast<U8CPU>(rgb & 0xFFU));
}

bool compile_svg_icon(std::string_view svg, SkPath& out_path,
        SkColor& out_color, float& out_stroke_width) {
    out_color = SkColorSetRGB(0x06, 0xB6, 0xD4);
    out_stroke_width = 2.4F;

    SkPathBuilder builder;
    bool has_geometry = false;
    std::size_t pos = 0;
    while (pos < svg.size()) {
        const auto open = svg.find('<', pos);
        if (open == std::string_view::npos) break;
        const auto close = svg.find('>', open + 1);
        if (close == std::string_view::npos) break;
        const std::string_view tag = svg.substr(open, close - open + 1);
        pos = close + 1;

        if (tag.starts_with("<svg")) {
            if (const auto stroke = extract_attribute(tag, "stroke")) {
                out_color = parse_hex_color(*stroke, out_color);
            }
            out_stroke_width = parse_float_attr(tag, "stroke-width", out_stroke_width);
        } else if (tag.starts_with("<path")) {
            if (const auto d = extract_attribute(tag, "d")) {
                SkPath segment;
                if (parse_svg_path(std::string{*d}, segment) && !segment.isEmpty()) {
                    builder.addPath(segment);
                    has_geometry = true;
                }
            }
        } else if (tag.starts_with("<rect")) {
            const float x = parse_float_attr(tag, "x", 0.0F);
            const float y = parse_float_attr(tag, "y", 0.0F);
            const float width = parse_float_attr(tag, "width", 0.0F);
            const float height = parse_float_attr(tag, "height", 0.0F);
            const auto rx_attr = extract_attribute(tag, "rx");
            const auto ry_attr = extract_attribute(tag, "ry");
            float rx = rx_attr ? parse_float_attr(tag, "rx", 0.0F) : 0.0F;
            float ry = ry_attr ? parse_float_attr(tag, "ry", rx) : rx;
            if (!rx_attr && ry_attr) rx = ry;
            if (width > 0.0F && height > 0.0F) {
                const SkRect rect = SkRect::MakeXYWH(x, y, width, height);
                if (rx > 0.0F || ry > 0.0F) {
                    builder.addRRect(SkRRect::MakeRectXY(rect, rx, ry));
                } else {
                    builder.addRect(rect);
                }
                has_geometry = true;
            }
        }
    }

    if (!has_geometry) return false;
    out_path = builder.detach();
    return !out_path.isEmpty();
}

}

void HudSvgIcons::reset() {
    icons_ = {};
}

bool HudSvgIcons::draw(SkCanvas* canvas, HudIcon icon, float x, float y, float size) {
    if (!canvas || size <= 0.0F) return false;
    const auto index = static_cast<std::size_t>(icon);
    if (index >= icons_.size()) return false;

    auto& entry = icons_[index];
    if (!entry.attempted) {
        entry.attempted = true;
        entry.ready = compile_svg_icon(
            kSvgSources[index], entry.path, entry.stroke_color, entry.stroke_width);
    }
    if (!entry.ready) return false;

    SkAutoCanvasRestore guard(canvas, true);
    canvas->translate(x, y);
    const float scale = size / 24.0F;
    canvas->scale(scale, scale);

    SkPaint paint;
    paint.setAntiAlias(true);
    paint.setStyle(SkPaint::kStroke_Style);
    paint.setColor(entry.stroke_color);
    paint.setStrokeWidth(entry.stroke_width);
    paint.setStrokeCap(SkPaint::kRound_Cap);
    paint.setStrokeJoin(SkPaint::kRound_Join);
    canvas->drawPath(entry.path, paint);
    return true;
}

}
