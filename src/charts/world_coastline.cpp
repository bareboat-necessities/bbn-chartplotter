/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "charts/world_coastline.hpp"

#include "world_coastline_data.hpp"

#include <iterator>
#include <utility>

namespace chart {
namespace {

// The NODTA and LANDA colors of the S-101 day, dusk and night palettes.
struct Uncharted {
    std::uint32_t water, land;
};
constexpr Uncharted uncharted[]{{color(147, 174, 187), color(191, 190, 143)},
                                {color(64, 77, 83), color(64, 64, 46)},
                                {color(23, 30, 33), color(23, 22, 14)}};

Chart loadWorldCoastline() {
    Chart coastline{};
    coastline.name = "Natural Earth 1:50m world coastline";
    // Generated blocks contain a vertex count followed by projected metre pairs.
    for (auto it = std::begin(worldLand); it != std::end(worldLand);) {
        const int count = *it++;
        Tile tile{};
        tile.layer = ChartLayer::coastline;
        tile.origin = {static_cast<double>(it[0]), static_cast<double>(it[1])};
        auto& vertices = tile.vertices.uniform(paletteToken(worldCoastlinePaletteIndex));
        vertices.reserve(count);
        for (int i = 0; i < count; ++i) {
            const Point point{static_cast<double>(*it++), static_cast<double>(*it++)};
            tile.bounds.include(point);
            vertices.push_back({static_cast<float>(point.x - tile.origin.x),
                                static_cast<float>(point.y - tile.origin.y)});
        }
        coastline.bounds.merge(tile.bounds);
        coastline.tiles.push_back(std::move(tile));
    }
    return coastline;
}

} // namespace

const Chart& worldCoastline() {
    static const auto coastline = loadWorldCoastline();
    return coastline;
}

std::uint32_t noDataColor(ChartPalette palette) { return uncharted[static_cast<std::size_t>(palette)].water; }

std::uint32_t worldCoastlineColor(std::uint32_t background) {
    for (const auto& [water, land] : uncharted)
        if (background == water) return land;
    // A subdued warm tint relative to any other no-data color.
    const auto red = background & 0xffU;
    const auto green = (background >> 8U) & 0xffU;
    const auto blue = (background >> 16U) & 0xffU;
    return color(std::min(red + 32, 255U), std::min(green + 20, 255U), blue > 12 ? blue - 12 : 0);
}

} // namespace chart
