/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "charts/openseamap_land_surface.hpp"

#include "core/chart.hpp"
#include "enc/openseamap.hpp"
#include "enc/portrayal_sqlite.hpp"
#include "scheduler/resource_manager.hpp"

#include <ogr_api.h>
#include <ogr_geometry.h>

#include <array>
#include <cmath>
#include <iostream>
#include <memory>
#include <optional>
#include <syncstream>
#include <type_traits>

namespace chart {
namespace {

namespace fs = std::filesystem;
using Geometry = std::unique_ptr<OGRGeometry>;
using Prepared = std::unique_ptr<std::remove_pointer_t<OGRPreparedGeometryH>, decltype(&OGRDestroyPreparedGeometry)>;
using portrayal_sqlite::Statement;
constexpr double landChunkDegrees = 0.5;
constexpr unsigned maxSubdivisionDepth = 8;

void checkStop(std::stop_token stop) {
    if (stop.stop_requested()) throw std::runtime_error("OpenSeaMap marine surface preparation canceled");
}

Geometry readPolygon(std::span<const std::uint8_t> bytes) {
    OGRGeometry* result{};
    if (OGRGeometryFactory::createFromWkb(bytes.data(), nullptr, &result, bytes.size(), wkbVariantIso) != OGRERR_NONE) {
        throw std::runtime_error("Cannot read staged OpenSeaMap marine geometry");
    }
    return Geometry(result);
}

bool hasArea(const OGRGeometry& shape) {
    return !shape.IsEmpty() && shape.getDimension() == 2;
}

OGRPolygon rectangle(Bounds bounds) {
    OGRLinearRing ring;
    ring.addPoint(bounds.west, bounds.south);
    ring.addPoint(bounds.east, bounds.south);
    ring.addPoint(bounds.east, bounds.north);
    ring.addPoint(bounds.west, bounds.north);
    ring.closeRings();
    OGRPolygon polygon;
    if (polygon.addRing(&ring) != OGRERR_NONE) throw std::runtime_error("Cannot create OpenSeaMap land chunk");
    return polygon;
}

class MarineSurfaceSpool {
public:
    MarineSurfaceSpool(OGRGeometry& footprint, const fs::path& workspace, std::size_t workingBytes,
                       std::uintmax_t temporaryDiskBytes, std::stop_token stop)
        : footprint_(footprint), prepared_(OGRCreatePreparedGeometry(OGRGeometry::ToHandle(&footprint)),
                                           OGRDestroyPreparedGeometry),
          workspace_(workspace), temporaryDiskBytes_(temporaryDiskBytes), geometryLimit_(workingBytes / 16),
          stop_(stop), database_(workspace / "marine-surface.sqlite", stop,
            "CREATE TABLE pieces(id INTEGER PRIMARY KEY, geometry BLOB NOT NULL);"
            "CREATE VIRTUAL TABLE extents USING rtree(id, west, east, south, north); BEGIN;"),
          append_(database_.get(), "INSERT INTO pieces(geometry) VALUES(?1)"),
          index_(database_.get(), "INSERT INTO extents VALUES(last_insert_rowid(),?1,?2,?3,?4)"),
          find_(database_.get(), "SELECT p.geometry FROM extents e JOIN pieces p USING(id)"
                                 " WHERE e.west<=?1 AND e.east>=?2 AND e.south<=?3 AND e.north>=?4") {}

    void add(const ChartFeature& piece) {
        checkDisk(2 * piece.geometry.size());
        const auto& bounds = piece.bounds.value();
        append_.run(std::span(piece.geometry));
        index_.run(bounds.minX, bounds.maxX, bounds.minY, bounds.maxY);
    }

    void finish() {
        portrayal_sqlite::execute(database_.get(), "COMMIT");
        checkDisk(0);
    }

    // An empty optional asks the caller for smaller geographic work. An
    // engaged result can contain an empty polygon for an entirely wet cell.
    std::optional<Geometry> dryPart(Bounds bounds) {
        checkStop(stop_);
        auto box = rectangle(bounds);
        const auto handle = OGRGeometry::ToHandle(&box);
        if (!(prepared_ ? OGRPreparedGeometryIntersects(prepared_.get(), handle) : footprint_.Intersects(&box))) {
            return Geometry{};
        }
        const auto contained = prepared_ && OGRPreparedGeometryContains(prepared_.get(), handle);
        Geometry land(contained ? box.clone() : box.Intersection(&footprint_));
        if (!land) throw std::runtime_error("Cannot intersect OpenSeaMap land chunk with its source footprint");
        if (!hasArea(*land)) return Geometry{};
        if (land->WkbSize() > geometryLimit_) return std::nullopt;
        find_.bind(bounds.east, bounds.west, bounds.north, bounds.south);
        while (find_.next()) {
            checkStop(stop_);
            const auto water = readPolygon(find_.blob(0));
            Geometry remaining(land->Difference(water.get()));
            if (!remaining) throw std::runtime_error("Cannot subtract the FOSSGIS ocean from OpenSeaMap land");
            if (!hasArea(*remaining)) {
                find_.reset();
                return Geometry{};
            }
            if (remaining->WkbSize() > geometryLimit_) {
                find_.reset();
                return std::nullopt;
            }
            land = std::move(remaining);
        }
        find_.reset();
        return land;
    }

    void checkDisk(std::uintmax_t nextBytes) {
        checkStop(stop_);
        constexpr std::uintmax_t pageOverhead = 65536;
        if (nextBytes > temporaryDiskBytes_ || pageOverhead > temporaryDiskBytes_ - nextBytes) {
            throw ResourcePressure("OpenSeaMap marine surface exceeds its temporary disk budget");
        }
        const auto limit = temporaryDiskBytes_ - nextBytes - pageOverhead;
        std::uintmax_t used{};
        for (const auto& file : fs::directory_iterator(workspace_)) {
            if (!file.is_regular_file()) continue;
            const auto bytes = file.file_size();
            if (bytes > limit - used) throw ResourcePressure("OpenSeaMap marine surface exceeds its temporary disk budget");
            used += bytes;
        }
        if (fs::space(workspace_).available < nextBytes + pageOverhead) {
            throw ResourcePressure("Insufficient free temporary storage for OpenSeaMap marine surface");
        }
    }

private:
    const OGRGeometry& footprint_;
    Prepared prepared_;
    fs::path workspace_;
    std::uintmax_t temporaryDiskBytes_;
    std::size_t geometryLimit_;
    std::stop_token stop_;
    portrayal_sqlite::Database database_;
    Statement append_, index_, find_;
};

std::size_t emitLand(const OGRGeometry& shape, const std::string& id, std::size_t& part,
                     MarineSurfaceSpool& spool, const ChartRecordConsumer& consume) {
    switch (wkbFlatten(shape.getGeometryType())) {
    case wkbPolygon: {
        if (shape.IsEmpty()) return 0;
        spool.checkDisk(shape.WkbSize());
        ChartFeature record;
        record.sourceId = id + ":" + std::to_string(part++);
        record.sourceType = "osm:land-surface";
        record.type = "LandArea";
        record.conversion = "Geofabrik footprint minus FOSSGIS marine water polygons";
        record.sourceAttributes.push_back({"geometrySource", std::string("Geofabrik footprint and FOSSGIS coastline")});
        record.geometry.resize(shape.WkbSize());
        if (shape.exportToWkb(wkbNDR, record.geometry.data(), wkbVariantIso) != OGRERR_NONE) {
            throw std::runtime_error("Cannot encode OpenSeaMap dry land");
        }
        OGREnvelope envelope;
        shape.getEnvelope(&envelope);
        record.bounds = FeatureBounds{envelope.MinX, envelope.MinY, envelope.MaxX, envelope.MaxY};
        consume(record);
        return 1;
    }
    case wkbMultiPolygon:
    case wkbGeometryCollection: {
        std::size_t count{};
        for (const auto* child : *shape.toGeometryCollection()) count += emitLand(*child, id, part, spool, consume);
        return count;
    }
    default:
        return 0;
    }
}

std::size_t prepareLand(MarineSurfaceSpool& spool, Bounds chunk,
                        const std::string& id, unsigned depth, const ChartRecordConsumer& consume) {
    const auto land = spool.dryPart(chunk);
    if (land) {
        std::size_t part{};
        return *land ? emitLand(**land, id, part, spool, consume) : 0;
    }
    if (depth == maxSubdivisionDepth) throw ResourcePressure("OpenSeaMap dry land exceeds the ingestion memory budget");
    const auto center = chunk.center();
    const std::array children{
        Bounds{chunk.west, chunk.south, center.x, center.y}, Bounds{center.x, chunk.south, chunk.east, center.y},
        Bounds{chunk.west, center.y, center.x, chunk.north}, Bounds{center.x, center.y, chunk.east, chunk.north}};
    std::size_t count{};
    for (std::size_t i = 0; i < children.size(); ++i) {
        count += prepareLand(spool, children[i], id + "." + std::to_string(i), depth + 1, consume);
    }
    return count;
}

} // namespace

void decodeOpenSeaMapMarineSurface(const fs::path& ocean, OGRGeometry& footprint, std::string_view cell,
                                   const fs::path& workspace, std::size_t workingBytes,
                                   std::uintmax_t temporaryDiskBytes, std::stop_token stop,
                                   const ChartRecordConsumer& consume) {
    MarineSurfaceSpool spool(footprint, workspace, workingBytes, temporaryDiskBytes, stop);
    decodeOpenSeaMapSurface(ocean, footprint, true, workingBytes, stop, [&](const auto& feature) {
        spool.add(feature);
        consume(feature);
    });
    spool.finish();

    OGREnvelope envelope;
    footprint.getEnvelope(&envelope);
    const auto west = static_cast<int>(std::floor(envelope.MinX / landChunkDegrees));
    const auto east = static_cast<int>(std::ceil(envelope.MaxX / landChunkDegrees));
    const auto south = static_cast<int>(std::floor(envelope.MinY / landChunkDegrees));
    const auto north = static_cast<int>(std::ceil(envelope.MaxY / landChunkDegrees));
    const auto name = "openseamap:land-surface:" + std::string(cell) + ":";
    std::size_t count{};
    for (int y = south; y < north; ++y) {
        for (int x = west; x < east; ++x) {
            const Bounds chunk{x * landChunkDegrees, y * landChunkDegrees,
                               (x + 1) * landChunkDegrees, (y + 1) * landChunkDegrees};
            count += prepareLand(spool, chunk, name + std::to_string(x) + ":" + std::to_string(y), 0, consume);
        }
    }
    spool.checkDisk(0);
    std::osyncstream(std::clog) << "OpenSeaMap coastline-derived land polygons=" << count << '\n';
}

} // namespace chart
