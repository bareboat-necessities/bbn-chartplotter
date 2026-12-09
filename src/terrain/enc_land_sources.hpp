/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include <algorithm>
#include <array>
#include <optional>
#include <string_view>

namespace harbor {

inline constexpr std::array<std::string_view, 4> naturalLandElevationLayers{
    "LNDELV", "COALNE", "SLOTOP", "VEGATN"
};

constexpr bool isNaturalLandElevation(std::string_view name,
                                      std::optional<double> slopeCategory = std::nullopt) {
    if (name == "SLOTOP") {
        // S-57 CATSLO identifies dunes, hills, pingos, cliffs, and scree with codes 3–7.
        constexpr std::array naturalSlopes{3.0, 4.0, 5.0, 6.0, 7.0};
        return slopeCategory && std::ranges::find(naturalSlopes, *slopeCategory) != naturalSlopes.end();
    }
    return std::ranges::find(naturalLandElevationLayers, name) != naturalLandElevationLayers.end();
}

} // namespace harbor
