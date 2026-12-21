/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "core/chart.hpp"

#include <fstream>
#include <iostream>
#include <iterator>

#include <geos_c.h>

#include <stdexcept>
#include <utility>

using namespace chart;

// Precompute the fixed land mesh once, off the viewer's startup path.
int main(int argc, char** argv) try {
    if (argc != 3) throw std::runtime_error("Expected land GeoJSON and output header paths");
    std::ifstream input(argv[1], std::ios::binary);
    input.exceptions(std::ios::badbit);
    const std::string json{std::istreambuf_iterator<char>(input), {}};
    if (json.empty()) throw std::runtime_error("Missing Natural Earth land data");
    std::ofstream output(argv[2]);
    output.exceptions(std::ios::badbit | std::ios::failbit);
    const std::unique_ptr<GEOSContextHandle_HS, decltype(&GEOS_finish_r)> context(GEOS_init_r(), GEOS_finish_r);
    const auto ctx = context.get();
    if (!ctx) throw std::runtime_error("Cannot initialize world coastline geometry");

    const auto releaseReader = [ctx](GEOSGeoJSONReader* reader) { GEOSGeoJSONReader_destroy_r(ctx, reader); };
    const std::unique_ptr<GEOSGeoJSONReader, decltype(releaseReader)> reader(
        GEOSGeoJSONReader_create_r(ctx), releaseReader);
    if (!reader) throw std::runtime_error("Cannot initialize the world coastline reader");
    const auto releaseGeometry = [ctx](GEOSGeometry* shape) { GEOSGeom_destroy_r(ctx, shape); };
    using Geometry = std::unique_ptr<GEOSGeometry, decltype(releaseGeometry)>;
    const Geometry land(GEOSGeoJSONReader_readGeometry_r(ctx, reader.get(), json.c_str()),
                        releaseGeometry);
    if (!land) throw std::runtime_error("Cannot read the bundled world coastline");

    output << "#pragma once\nnamespace chart {\ninline constexpr int worldLand[] = {\n";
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

            output << faces * 3 << ",\n";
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
                    output << static_cast<int>(x) << ',' << static_cast<int>(std::round(projected.y)) << ",\n";
                }
            }
        }
    }
    output << "};\n}\n";
    output.close();
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
