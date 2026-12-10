/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "core/chart.hpp"

namespace chart {

class ResourceReservation;

struct Raster {
    Bounds bounds;
    std::uint32_t width{};
    std::uint32_t height{};
    // Straight-alpha RGBA8 in sRGB, from the north edge to the south edge.
    std::vector<std::uint8_t> rgba;
};

struct ChartRasterTile {
    Raster raster;
    // Draw only this interior. The surrounding pixels are used by filtering.
    Bounds bounds;
    std::shared_ptr<ResourceReservation> memory;
};

// Visible tiles of an immutable chart generation, with chart inspection metadata.
struct ChartRasterPage {
    Raster raster;
    std::vector<std::shared_ptr<const ChartRasterTile>> tiles;
    double metresPerPixel{};
    double requestedMetresPerPixel{};
    std::string title;
    std::string producer;
    std::string edition;
    std::string revision;
    std::string publicationDate;
    std::string notice;
    std::string terms;

    [[nodiscard]] bool hasPixels() const { return !tiles.empty() || !raster.rgba.empty(); }
};

} // namespace chart
