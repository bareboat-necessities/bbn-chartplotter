/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "charts/world_coastline.hpp"

#include "world_coastline_data.hpp"

#include <geos_c.h>

#include <stdexcept>
#include <utility>

namespace chart {
namespace {

Chart loadWorldCoastline() {
    const std::unique_ptr<GEOSContextHandle_HS, decltype(&GEOS_finish_r)> context(GEOS_init_r(), GEOS_finish_r);
    const auto ctx = context.get();
    if (!ctx) throw std::runtime_error("Cannot initialize world coastline geometry");

    const auto releaseReader = [ctx](GEOSGeoJSONReader* reader) { GEOSGeoJSONReader_destroy_r(ctx, reader); };
    const std::unique_ptr<GEOSGeoJSONReader, decltype(releaseReader)> reader(
        GEOSGeoJSONReader_create_r(ctx), releaseReader);
    if (!reader) throw std::runtime_error("Cannot initialize the world coastline reader");
    const auto releaseGeometry = [ctx](GEOSGeometry* shape) { GEOSGeom_destroy_r(ctx, shape); };
    using Geometry = std::unique_ptr<GEOSGeometry, decltype(releaseGeometry)>;
    const Geometry land(GEOSGeoJSONReader_readGeometry_r(ctx, reader.get(), worldCoastlineGeoJson),
                        releaseGeometry);
    if (!land) throw std::runtime_error("Cannot read the bundled world coastline");

    Chart coastline{};
    coastline.name = "Natural Earth 1:110m world coastline";
    // Clip before triangulating so even continent-sized polygons have useful culling bounds.
    constexpr int tileDegrees = 30;
    for (int south = -90; south < 90; south += tileDegrees) {
        const auto bottom = std::max(-maximumLatitude, static_cast<double>(south));
        const auto top = std::min(maximumLatitude, static_cast<double>(south + tileDegrees));
        for (int west = -180; west < 180; west += tileDegrees) {
            const auto east = west + tileDegrees;
            const Geometry clipped(GEOSClipByRect_r(ctx, land.get(), west, bottom, east, top), releaseGeometry);
            if (!clipped) throw std::runtime_error("Cannot clip the world coastline");
            const Geometry mesh(GEOSConstrainedDelaunayTriangulation_r(ctx, clipped.get()), releaseGeometry);
            if (!mesh) throw std::runtime_error("Cannot triangulate the world coastline");
            const auto faces = GEOSGetNumGeometries_r(ctx, mesh.get());
            if (faces < 0) throw std::runtime_error("Cannot enumerate the world coastline triangles");
            if (faces == 0) continue;

            Tile tile{};
            const auto center = mercator(west + tileDegrees / 2, (bottom + top) * 0.5);
            tile.origin = {std::round(center.x), std::round(center.y)};
            tile.layer = ChartLayer::coastline;
            tile.vertices.reserve(static_cast<std::size_t>(faces) * 3);
            for (int i = 0; i < faces; ++i) {
                const auto* face = GEOSGetGeometryN_r(ctx, mesh.get(), i);
                const auto* ring = GEOSGetExteriorRing_r(ctx, face);
                const auto* coordinates = ring ? GEOSGeom_getCoordSeq_r(ctx, ring) : nullptr;
                for (unsigned vertex = 0; vertex < 3; ++vertex) {
                    double longitude{}, latitude{};
                    if (!coordinates || !GEOSCoordSeq_getXY_r(ctx, coordinates, vertex, &longitude, &latitude)) {
                        throw std::runtime_error("Invalid vertex in the world coastline");
                    }
                    const auto projected = mercator(longitude, latitude);
                    // Whole metres stay exact in these tile-local floats. Adjacent tiles
                    // meet at identical coordinates, and the two date-line copies overlap.
                    const auto x = std::abs(longitude) == 180
                        ? std::copysign(std::ceil(worldWidth * 0.5), longitude) : std::round(projected.x);
                    const Point point{x, std::round(projected.y)};
                    tile.bounds.include(point);
                    tile.vertices.push_back({static_cast<float>(point.x - tile.origin.x),
                                             static_cast<float>(point.y - tile.origin.y),
                                             0, 0, paletteToken(worldCoastlinePaletteIndex)});
                }
            }
            coastline.bounds.merge(tile.bounds);
            coastline.tiles.push_back(std::move(tile));
        }
    }
    return coastline;
}

} // namespace

const Chart& worldCoastline() {
    static const auto coastline = loadWorldCoastline();
    return coastline;
}

std::uint32_t worldCoastlineColor(std::uint32_t background) {
    // A subdued warm tint relative to the selected palette's no-data color.
    const auto red = background & 0xffU;
    const auto green = (background >> 8U) & 0xffU;
    const auto blue = (background >> 16U) & 0xffU;
    return color(std::min(red + 32, 255U), std::min(green + 20, 255U), blue > 12 ? blue - 12 : 0);
}

} // namespace chart
