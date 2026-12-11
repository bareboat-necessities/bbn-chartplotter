/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "portrayal/palette.hpp"
#include "portrayal/scene.hpp"

#include <charconv>
#include <stdexcept>

namespace chart {
namespace {

constexpr std::uint32_t rgb_mask = 0x00ff'ffffU;
// Token colors: red 1, green 2, blue is the token's index in name order.
constexpr std::uint32_t token_mask = 0x0000'ffffU;
constexpr std::uint32_t token_marker = rgba(1, 2, 0, 0);

constexpr std::uint32_t token_color(std::size_t index) {
    return rgba(1, 2, static_cast<std::uint32_t>(index));
}

} // namespace

std::string_view palette_name(ChartPalette palette) {
    switch (palette) {
        case ChartPalette::day: return "day";
        case ChartPalette::dusk: return "dusk";
        case ChartPalette::night: return "night";
    }
    throw std::invalid_argument("Unknown chart palette");
}

std::uint32_t unknownDepthWaterColor(ChartPalette palette) {
    switch (palette) {
        case ChartPalette::day: return rgba(189, 223, 242);
        case ChartPalette::dusk: return rgba(56, 95, 117);
        case ChartPalette::night: return rgba(24, 48, 63);
    }
    throw std::invalid_argument("Unknown chart palette");
}

std::uint32_t unknownDepthWaterPatternColor(ChartPalette palette) {
    switch (palette) {
        case ChartPalette::day: return rgba(108, 163, 197);
        case ChartPalette::dusk: return rgba(36, 66, 89);
        case ChartPalette::night: return rgba(12, 30, 45);
    }
    throw std::invalid_argument("Unknown chart palette");
}

ShorelineContextColors shorelineContextColors(std::uint32_t land, std::uint32_t landDetail) {
    const auto blend = [&](unsigned detailPercent) {
        const auto channel = [&](unsigned shift) {
            const auto background = (land >> shift) & 0xffU;
            const auto detail = (landDetail >> shift) & 0xffU;
            return ((100 - detailPercent) * background + detailPercent * detail + 50) / 100;
        };
        return rgba(channel(0), channel(8), channel(16));
    };
    return {blend(55), blend(30)};
}

PaletteColors::NamedColors PaletteColors::parse(std::string_view stylesheet) {
    NamedColors result;
    while (!stylesheet.empty()) {
        const auto line_end = stylesheet.find('\n');
        const auto line = stylesheet.substr(0, line_end);
        stylesheet.remove_prefix(line_end == std::string_view::npos ? stylesheet.size() : line_end + 1);
        if (!line.starts_with(".f")) {
            continue;
        }
        const auto name_end = line.find_first_of(" \t{", 2);
        const auto fill = line.find("fill:#", name_end);
        if (name_end == std::string_view::npos || fill == std::string_view::npos) {
            continue;
        }
        constexpr std::size_t prefix_size = std::string_view("fill:#").size();
        const auto hex = line.substr(fill + prefix_size, 6);
        std::uint32_t rgb{};
        const auto* end = hex.data() + hex.size();
        const auto parsed = std::from_chars(hex.data(), end, rgb, 16);
        if (hex.size() != 6 || parsed.ec != std::errc{} || parsed.ptr != end) {
            throw std::runtime_error("Invalid color value in IHO S-101 symbol stylesheet");
        }
        const auto token = line.substr(2, name_end - 2);
        if (!result.try_emplace(std::string(token), rgba(rgb >> 16U, (rgb >> 8U) & 0xffU, rgb & 0xffU)).second) {
            throw std::runtime_error("Duplicate color name in IHO S-101 symbol stylesheet");
        }
    }
    if (result.size() != 67) {
        throw std::runtime_error("Incomplete color table in IHO S-101 symbol stylesheet");
    }
    return result;
}

PaletteColors::PaletteColors(std::string_view day_stylesheet, std::string_view selected_stylesheet)
    : PaletteColors(parse(day_stylesheet), parse(selected_stylesheet)) {}

PaletteColors PaletteColors::tokens(std::string_view day_stylesheet) {
    const auto day = parse(day_stylesheet);
    NamedColors tokens;
    std::size_t index = 0;
    for (const auto& entry : day) tokens.emplace(entry.first, token_color(index++));
    PaletteColors result(day, std::move(tokens));
    result.by_token_.clear();
    return result;
}

PaletteColors::PaletteColors(const NamedColors& day, NamedColors selected) : named_(std::move(selected)) {
    for (const auto& [token, rgba] : day) {
        const auto selected = named_.find(token);
        if (selected == named_.end()) {
            throw std::runtime_error("IHO S-101 color tables have different color names");
        }
        from_day_.try_emplace(rgba & rgb_mask, selected->second & rgb_mask);
    }

    // The legacy fallback geometry uses these palette tokens for shared DAY RGB values.
    // Named instructions take the exact token, including the aliases in these groups.
    for (const auto* token : {"CHBLK", "DEPCN", "DEPDW", "LANDA", "LANDF"}) {
        from_day_[day.at(token) & rgb_mask] = named_.at(token) & rgb_mask;
    }
    by_token_.reserve(named_.size());
    for (const auto& entry : named_) by_token_.push_back(entry.second & rgb_mask);
}

std::uint32_t PaletteColors::color(std::string_view token) const {
    const auto color = named_.find(token);
    return color == named_.end() ? 0 : color->second;
}

std::uint32_t PaletteColors::from_day(std::uint32_t rgba) const {
    if (rgba == 0) {
        return 0;
    }
    const auto color = from_day_.find(rgba & rgb_mask);
    return color == from_day_.end() ? rgba : color->second | (rgba & ~rgb_mask);
}

std::uint32_t PaletteColors::resolve(std::uint32_t rgba) const {
    if ((rgba & token_mask) != token_marker) {
        return rgba;
    }
    const auto index = (rgba >> 16U) & 0xffU;
    return index < by_token_.size() ? by_token_[index] | (rgba & ~rgb_mask) : rgba;
}

} // namespace chart
