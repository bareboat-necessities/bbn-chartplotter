/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "core/chart.hpp"

namespace chart {

class ResourceReservation;

enum class RasterScaling { original, smooth, detail, xbrz };

struct Raster {
    Bounds bounds;
    std::uint32_t width{};
    std::uint32_t height{};
    // Straight-alpha RGBA8 in sRGB, from the north edge to the south edge.
    std::vector<std::uint8_t> rgba;
};

// The latest viewport whose raster layers were all ready to paint.
struct ChartRasterViewport {
    View camera;
    Bounds bounds;

    [[nodiscard]] bool sameProjection(View view) const {
        return view.metersPerPixel == camera.metersPerPixel && view.rotation == camera.rotation &&
            view.tilt == camera.tilt;
    }

    bool operator==(const ChartRasterViewport&) const = default;
};

[[nodiscard]] inline bool sameRasterScale(double previous, double requested, double samplingFloor = 0) {
    // A wheel notch changes the scale by about 19%. Smaller scale changes can reuse the page.
    constexpr double tolerance = 1.14;
    if (previous <= 0 || requested <= 0) return false;
    previous = std::max(previous, samplingFloor);
    requested = std::max(requested, samplingFloor);
    return requested >= previous / tolerance && requested <= previous * tolerance;
}

struct ChartRasterTile {
    Raster raster;
    // Draw only this interior. The surrounding pixels are used by filtering.
    Bounds bounds;
    std::shared_ptr<ResourceReservation> memory;
    bool filtered{};
};

// Visible tiles of an immutable chart generation, with chart inspection metadata.
struct ChartRasterPage {
    Raster raster;
    std::vector<std::shared_ptr<const ChartRasterTile>> tiles;
    // Original tiles stay available for inspection. Filtered pages have
    // identical bounds and are activated only when the entire set is ready.
    std::vector<std::shared_ptr<const ChartRasterTile>> filteredTiles;
    double metresPerPixel{};
    double requestedMetresPerPixel{};
    double minimumProjectedMetresPerPixel{};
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
