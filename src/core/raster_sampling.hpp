/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "core/coordinates.hpp"
#include "core/raster.hpp"

#include <algorithm>
#include <cmath>

namespace chart {

// Match the atlas and raster samplers: linear filtering and a single clamped mip level.
template<class Image, class ReadAlpha>
inline double sampledAlpha(const Image& extent, double u, double v, ReadAlpha readAlpha) {
    const auto position = [](double coordinate, std::uint32_t size) {
        return std::clamp(coordinate * size - 0.5, 0.0, static_cast<double>(size - 1));
    };
    const double x = position(u, extent.width), y = position(v, extent.height);
    const auto x0 = static_cast<std::size_t>(x), y0 = static_cast<std::size_t>(y);
    const auto x1 = std::min<std::size_t>(x0 + 1, extent.width - 1);
    const auto y1 = std::min<std::size_t>(y0 + 1, extent.height - 1);
    const auto row = [&](std::size_t i) {
        return std::lerp(readAlpha(i * extent.width + x0), readAlpha(i * extent.width + x1), x - x0);
    };
    return std::lerp(row(y0), row(y1), y - y0);
}

inline Point rasterCoordinates(Bounds bounds, Point point) {
    return {(point.x - bounds.west) / (bounds.east - bounds.west),
            (bounds.north - point.y) / (bounds.north - bounds.south)};
}

// Chart picking and resident piano keys use the same wrapped, nontransparent
// coverage. Padding contributes to interpolation but never extends the tile.
inline bool rasterCovers(const Raster& raster, Bounds interior, Point projected) {
    if (!interior.valid() || !raster.bounds.valid() || !raster.width || !raster.height ||
        raster.width > raster.rgba.size() / 4 / raster.height ||
        !(raster.bounds.east > raster.bounds.west && raster.bounds.north > raster.bounds.south)) return false;
    const auto point = nearestWorldCopy(projected, interior.center().x);
    if (!interior.contains({point.x, point.y, point.x, point.y})) return false;
    const auto uv = rasterCoordinates(raster.bounds, point);
    return sampledAlpha(raster, uv.x, uv.y, [&](std::size_t i) { return raster.rgba[4 * i + 3]; }) > 0;
}

} // namespace chart
