/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "core/tile_vertices.hpp"
#include "portrayal/portrayal_bundle.hpp"
#include "portrayal/scene.hpp"

#include <array>
#include <numeric>
#include <span>

namespace chart {

// PointGeometry emits a,b,c,b,d,c for each sector arc segment or ray.
// Retain both end normals so adjacent arcs meet. The black casing and
// colored centre use the same display scale and keep their width ratio.
inline std::array<Vertex, 6> lightStroke(std::span<const ChartVertex, 6> quad, double stretch) {
    constexpr auto pixelsPerMetre = static_cast<float>(portrayal_pixels_per_mm / default_metres_per_mm);
    const auto scale = -static_cast<float>(stretch / pixelsPerMetre);
    const auto corner = [&](const ChartVertex& p, const ChartVertex& q) {
        return Vertex{std::midpoint(p.x, q.x), std::midpoint(p.y, q.y),
                      (p.x - q.x) * (pixelsPerMetre / 2), (p.y - q.y) * (pixelsPerMetre / 2),
                      p.color, -1, 0, scale};
    };
    const auto a = corner(quad[0], quad[1]);
    const auto b = corner(quad[1], quad[0]);
    const auto c = corner(quad[2], quad[4]);
    const auto d = corner(quad[4], quad[2]);
    return {a, b, c, b, d, c};
}

// The smallest size of a light figure, relative to its catalogue size.
inline constexpr float minimumLightFigureScale = 0.45F;

// Light rings, sector arcs and short sector legs have a size in display
// millimetres. Keep them that size on screen around their light. Views wider
// than the compilation scale shrink them gradually to a legible minimum, so
// neighbouring lights stay distinct. The scale is in projected metres per pixel.
inline std::array<Vertex, 6> lightFigure(std::span<const ChartVertex, 6> quad, Point center,
                                         double fullSizeMetresPerPixel) {
    constexpr auto pixelsPerMetre = portrayal_pixels_per_mm / default_metres_per_mm;
    std::array<Vertex, 6> result;
    for (std::size_t i = 0; i < quad.size(); ++i) {
        result[i] = {static_cast<float>(center.x), static_cast<float>(center.y),
                     static_cast<float>((quad[i].x - center.x) * pixelsPerMetre),
                     static_cast<float>((quad[i].y - center.y) * pixelsPerMetre),
                     quad[i].color, -1, minimumLightFigureScale, -static_cast<float>(fullSizeMetresPerPixel)};
    }
    return result;
}

} // namespace chart
