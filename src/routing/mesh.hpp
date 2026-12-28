#pragma once
#include "internal.hpp"
#include "compact_geometry.hpp"
#include "sqlite/sqlite.hpp"
#include <ogr_geometry.h>
#include <geos_c.h>
#include <cmath>
#include <bit>

namespace chart_api::chart::routing {
// Each record connects the three edge midpoints of a constrained triangle.
// Neighbouring triangles therefore share the same node. Coordinates are
// signed 1e-7 degree integers in little endian, independent of host ABI.
inline bool meshSource(std::string_view type) {
    return type == "DEPARE" || type == "DRGARE" || type == "DepthArea" || type == "DredgedArea";
}
inline bool decodeMesh(sqlite::Bytes bytes, Mesh *output) {
    if (bytes.empty() || bytes.size() % 24 || bytes.size() > (8U << 20))
        return false;
    auto read = [&]() {
        std::uint32_t value = 0;
        for (unsigned shift = 0; shift != 32; shift += 8) {
            value |= std::uint32_t(bytes.front()) << shift;
            bytes = bytes.subspan(1);
        }
        return std::bit_cast<std::int32_t>(value) / 1.e7;
    };
    while (!bytes.empty()) {
        Mesh::value_type tile;
        for (auto &p : tile) {
            p.longitude = read();
            p.latitude = read();
            if (std::abs(p.longitude) > 180 || std::abs(p.latitude) > 90)
                return false;
        }
        if (output && output->size() < 100000)
            output->push_back(tile);
    }
    return true;
}
inline std::vector<std::uint8_t> triangulate(sqlite::Bytes bytes, std::stop_token stop,
                                             std::vector<compact::Point> &corners) {
    if (bytes.size() > (2U << 20) || stop.stop_requested())
        return {};
    OGRGeometry *raw{};
    if (OGRGeometryFactory::createFromWkb(bytes.data(), nullptr, &raw, bytes.size(), wkbVariantIso) != OGRERR_NONE)
        return {};
    std::unique_ptr<OGRGeometry> area(raw);
    if (area->getDimension() != 2 || !area->IsValid())
        return {};
    auto ctx = GEOS_init_r();
    if (!ctx)
        return {};
    auto input = area->exportToGEOS(ctx);
    auto triangles = input ? GEOSConstrainedDelaunayTriangulation_r(ctx, input) : nullptr;
    std::unique_ptr<OGRGeometry> result(triangles ? OGRGeometryFactory::createFromGEOS(ctx, triangles) : nullptr);
    if (triangles)
        GEOSGeom_destroy_r(ctx, triangles);
    if (input)
        GEOSGeom_destroy_r(ctx, input);
    GEOS_finish_r(ctx);
    if (!result || wkbFlatten(result->getGeometryType()) != wkbGeometryCollection)
        return {};
    std::vector<std::uint8_t> out;
    auto write = [&](double v) {
        auto bits = std::uint32_t(std::llround(v * 1.e7));
        for (int shift = 0; shift != 32; shift += 8)
            out.push_back(std::uint8_t(bits >> shift));
    };
    for (auto part : *result->toGeometryCollection()) {
        if (stop.stop_requested() || wkbFlatten(part->getGeometryType()) != wkbPolygon)
            return {};
        auto ring = part->toPolygon()->getExteriorRing();
        if (!ring || ring->getNumPoints() != 4)
            return {};
        for (int i = 0; i < 3; ++i) {
            auto x = ring->getX(i), y = ring->getY(i);
            if (!(std::abs(x) <= 180 && std::abs(y) <= 90 && std::abs(x - ring->getX(i+1)) < 180))
                return {};
            corners.push_back({x, y});
            write((x + ring->getX(i+1)) / 2);
            write((y + ring->getY(i+1)) / 2);
        }
    }
    return out;
}
} // namespace chart_api::chart::routing
