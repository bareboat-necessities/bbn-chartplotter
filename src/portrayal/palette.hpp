/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace chart {

enum class ChartPalette { day, dusk, night };

std::string_view palette_name(ChartPalette palette);

// Catalogue colors occupy the low indexes. The last index is world land.
inline constexpr unsigned shorelineRoadPaletteIndex = 252;
inline constexpr unsigned shorelineBuildingPaletteIndex = 253;
inline constexpr unsigned unknownDepthWaterPaletteIndex = 254;
[[nodiscard]] std::uint32_t unknownDepthWaterColor(ChartPalette palette);
[[nodiscard]] std::uint32_t unknownDepthWaterPatternColor(ChartPalette palette);

struct ShorelineContextColors {
    std::uint32_t road;
    std::uint32_t building;
};

[[nodiscard]] ShorelineContextColors shorelineContextColors(std::uint32_t land, std::uint32_t landDetail);

class PaletteColors {
public:
    PaletteColors() = default;
    PaletteColors(std::string_view day_stylesheet, std::string_view selected_stylesheet);

    [[nodiscard]] static PaletteColors tokens(std::string_view day_stylesheet);

    // Named colors preserve distinctions between tokens that have the same DAY RGB.
    [[nodiscard]] std::uint32_t color(std::string_view token) const;
    [[nodiscard]] std::uint32_t from_day(std::uint32_t rgba) const;
    // Replaces a token color with this palette's color, keeping its alpha.
    [[nodiscard]] std::uint32_t resolve(std::uint32_t rgba) const;

private:
    using NamedColors = std::map<std::string, std::uint32_t, std::less<>>;
    static NamedColors parse(std::string_view stylesheet);
    PaletteColors(const NamedColors& day, NamedColors selected);

    NamedColors named_;
    std::unordered_map<std::uint32_t, std::uint32_t> from_day_;
    std::vector<std::uint32_t> by_token_;
};

} // namespace chart
