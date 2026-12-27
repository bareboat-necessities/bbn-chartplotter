/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "core/chart.hpp"

#include <fstream>
#include <iostream>
#include <iterator>

#include <geos_c.h>

#include <stdexcept>
#include <string_view>
#include <utility>

using namespace chart;

namespace {

// Outlines for the small world map of the pack panel, which draws at most
// three framebuffer pixels per degree. Drop everything it could not show.
void writeOverview(GEOSContextHandle_t ctx, const GEOSGeometry* land, std::ostream& output) {
    constexpr double grid = 0.1, tolerance = 0.3, minimumArea = 0.8;
    const auto release = [ctx](GEOSGeometry* shape) { GEOSGeom_destroy_r(ctx, shape); };
    using Geometry = std::unique_ptr<GEOSGeometry, decltype(release)>;
    const auto ring = [&](const GEOSGeometry* line, bool water) {
        const auto* coordinates = GEOSGeom_getCoordSeq_r(ctx, line);
        unsigned count{};
        if (!coordinates || !GEOSCoordSeq_getSize_r(ctx, coordinates, &count) || count < 4) {
            throw std::runtime_error("Invalid ring in the world overview");
        }
        const Geometry area(GEOSGeom_createPolygon_r(ctx, GEOSGeom_clone_r(ctx, line), nullptr, 0), release);
        double size{};
        if (!area || !GEOSArea_r(ctx, area.get(), &size)) throw std::runtime_error("Cannot measure the world overview");
        if (size < minimumArea) return;
        --count; // The closing vertex repeats the first one.
        output << (water ? -static_cast<int>(count) : static_cast<int>(count)) << ',';
        for (unsigned i = 0; i < count; ++i) {
            double longitude{}, latitude{};
            if (!GEOSCoordSeq_getXY_r(ctx, coordinates, i, &longitude, &latitude)) {
                throw std::runtime_error("Invalid vertex in the world overview");
            }
            output << (i % 12 ? "" : "\n") << std::lround(longitude / grid) << ',' << std::lround(latitude / grid) << ',';
        }
        output << '\n';
    };

    output << "// Natural Earth 1:50m land, written by build-world-coastline --overview\n"
              "// assets/ne_50m_land.geojson src/ui/world_overview.inc\n"
              "// A vertex count, negative for water inside the land before it, then\n"
              "// longitude and latitude pairs in tenths of a degree.\n";
    for (int i = 0, count = GEOSGetNumGeometries_r(ctx, land); i < count; ++i) {
        const Geometry simple(GEOSTopologyPreserveSimplify_r(ctx, GEOSGetGeometryN_r(ctx, land, i), tolerance), release);
        const Geometry snapped(simple ? GEOSGeom_setPrecision_r(ctx, simple.get(), grid, 0) : nullptr, release);
        if (!snapped) throw std::runtime_error("Cannot simplify the world overview");
        for (int j = 0, parts = GEOSGetNumGeometries_r(ctx, snapped.get()); j < parts; ++j) {
            const auto* polygon = GEOSGetGeometryN_r(ctx, snapped.get(), j);
            if (GEOSisEmpty_r(ctx, polygon) || GEOSGeomTypeId_r(ctx, polygon) != GEOS_POLYGON) continue;
            ring(GEOSGetExteriorRing_r(ctx, polygon), false);
            for (int k = 0, holes = GEOSGetNumInteriorRings_r(ctx, polygon); k < holes; ++k) {
                ring(GEOSGetInteriorRingN_r(ctx, polygon, k), true);
            }
        }
    }
}

} // namespace

// Precompute the fixed land mesh once, off the viewer's startup path.
int main(int argc, char** argv) try {
    const bool overview = argc == 4 && std::string_view(argv[1]) == "--overview";
    if (overview) ++argv;
    else if (argc != 3) throw std::runtime_error("Expected [--overview], land GeoJSON and output header paths");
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

    if (overview) {
        writeOverview(ctx, land.get(), output);
        output.close();
        return 0;
    }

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
