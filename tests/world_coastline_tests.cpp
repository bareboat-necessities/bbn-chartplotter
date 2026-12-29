/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "charts/chart_plan.hpp"
#include "charts/world_coastline.hpp"

#include <array>
#include <iostream>
#include <stdexcept>

int main() try {
    const auto expect = [](bool value, const char* message) {
        if (!value) throw std::runtime_error(message);
    };
    const auto& coastline = chart::worldCoastline();
    for (const auto& tile : coastline.tiles) {
        expect(tile.layer == chart::ChartLayer::coastline, "Coastline tile must use the base layer");
        expect(!tile.vertices.empty() && tile.vertices.size() % 3 == 0, "Coastline must contain complete triangles");
        expect(tile.bounds.east - tile.bounds.west <= chart::worldWidth / 12 + 1,
               "Coastline tile must be spatially bounded");
    }

    for (const auto land : {chart::Point{-100, 40}, chart::Point{-2, 52}, chart::Point{37, 0},
                            chart::Point{172, -43}, chart::Point{179.5, 66.5}, chart::Point{180.5, 66.5}}) {
        expect(chart::coverageContains(coastline, chart::mercator(land.x, land.y)),
               "Expected Natural Earth land in the coastline mesh");
    }
    for (const auto water : {chart::Point{-40, 30}, chart::Point{-150, 0}, chart::Point{180, 0}}) {
        expect(!chart::coverageContains(coastline, chart::mercator(water.x, water.y)),
               "Open ocean must show through the coastline mesh");
    }

    using chart::ChartPalette, chart::color;
    expect(chart::noDataColor(ChartPalette::day) == color(147, 174, 187) &&
               chart::worldCoastlineColor(chart::noDataColor(ChartPalette::day)) == color(191, 190, 143) &&
               chart::worldCoastlineColor(chart::noDataColor(ChartPalette::dusk)) == color(64, 64, 46) &&
               chart::worldCoastlineColor(chart::noDataColor(ChartPalette::night)) == color(23, 22, 14),
           "Uncharted land and water must have the colors of the S-101 palettes");

    const auto tiles = chart::chartTiles(coastline);
    const std::array active{&tiles};
    bool west{}, east{};
    const chart::ViewFootprint footprint({chart::mercator(180, 66.5), 1'000, 30, 45}, {320, 240});
    chart::forEachVisibleTile(active, footprint, [&](std::size_t, const chart::Tile&, double shift) {
        west |= shift == 0;
        east |= shift == chart::worldWidth;
    });
    expect(west && east, "Rotated and tilted antimeridian views must draw both world copies");
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
