/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "relief/enc_relief.hpp"
#include "relief/enc_polygon_union.hpp"
#include "relief/relief_profile.hpp"
#include "charts/charts.hpp"
#include "downloader/enc_archive.hpp"
#include "noaa/noaa_cell.hpp"
#include "scheduler/resource_manager.hpp"
#include "terrain/terrain.hpp"
#include "util/cache_file.hpp"
#include "util/gdal_registration.hpp"
#include "util/xxhash64.hpp"
#include "util/zstd_codec.hpp"

#ifdef BBN_HAS_FEATURE_DATABASE
#include "relief/enc_relief_model.hpp"
#endif

#include <cpl_error.h>
#include <gdal_priv.h>
#include <geos_c.h>
#include <ogr_api.h>
#include <ogr_spatialref.h>
#include <ogrsf_frmts.h>

#include <algorithm>
#include <array>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <initializer_list>
#include <mutex>
#include <numbers>
#include <span>
#include <stdexcept>

namespace chart {
namespace {

namespace fs = std::filesystem;

using Dataset = std::unique_ptr<GDALDataset, decltype(&GDALClose)>;
using Transform = std::unique_ptr<OGRCoordinateTransformation, decltype(&OCTDestroyCoordinateTransformation)>;
using Feature = std::unique_ptr<OGRFeature, decltype(&OGRFeature::DestroyFeature)>;
using Geometry = std::unique_ptr<OGRGeometry>;

constexpr std::uintmax_t maxSourceBytes = 32ULL << 20;
constexpr auto maxExpandedArchive = 128ULL << 20;
constexpr int maxGridSide = 720;
constexpr std::uint32_t maxControls = 750'000;
constexpr std::uint32_t maxContourSegments = 250'000;
constexpr std::uint32_t maxPolygonBytes = 8U << 20;
constexpr std::uint32_t maxDatumRegions = 4096;
constexpr std::uint32_t maxDatumRegionBytes = 16U << 20;
constexpr std::size_t maxDatumIdentifier = 512;
constexpr float noData = -32768.0F;
constexpr std::array cacheMagic{'E', 'N', 'C', 'R', 'E', 'L', '9', '\0'};
constexpr auto cacheDirectoryName = "relief-enc-v9";
constexpr std::size_t maxDatums = 64;

class EncStaging {
public:
    explicit EncStaging(const fs::path& parent) {
        auto path = (parent / ".enc-XXXXXX").string();
        if (!::mkdtemp(path.data())) throw std::runtime_error("Cannot stage ENC relief");
        path_ = std::move(path);
    }
    ~EncStaging() {
        std::error_code ignored;
        fs::remove_all(path_, ignored);
    }
    EncStaging(const EncStaging&) = delete;
    EncStaging& operator=(const EncStaging&) = delete;
    const fs::path& path() const { return path_; }

private:
    fs::path path_;
};

std::optional<double> number(const OGRFeature& feature, const char* name) {
    const int index = feature.GetFieldIndex(name);
    if (index < 0 || !feature.IsFieldSetAndNotNull(index)) return std::nullopt;
    const double value = feature.GetFieldAsDouble(index);
    return std::isfinite(value) && std::abs(value) <= 12'000 ? std::optional{value} : std::nullopt;
}

template<class Visitor>
void visitLayer(GDALDataset& cell, const char* name, std::stop_token stop, Visitor visitor) {
    if (auto* layer = cell.GetLayerByName(name)) {
        layer->ResetReading();
        while (!stop.stop_requested()) {
            Feature feature(layer->GetNextFeature(), &OGRFeature::DestroyFeature);
            if (!feature) break;
            const auto* geometry = feature->GetGeometryRef();
            if (geometry && !geometry->IsEmpty()) visitor(*feature, *geometry);
        }
    }
}

Dataset openCell(const fs::path& path) {
    const char* drivers[]{"S57", nullptr};
    const char* options[]{"UPDATES=APPLY", "SPLIT_MULTIPOINT=OFF", "LIST_AS_STRING=OFF",
                          "PRESERVE_EMPTY_NUMBERS=OFF", nullptr};
    return Dataset(static_cast<GDALDataset*>(GDALOpenEx(path.c_str(), GDAL_OF_VECTOR, drivers, options, nullptr)),
                   &GDALClose);
}

struct CellInfo {
    OGREnvelope coverage;
    double longitude{};
    double compilationScale{};
};

CellInfo cellInfo(GDALDataset& cell, std::stop_token stop) {
    CellInfo info;
    const auto merge = [&](const OGRGeometry& geometry) {
        OGREnvelope extent;
        geometry.getEnvelope(&extent);
        info.coverage.Merge(extent);
    };
    visitLayer(cell, "M_COVR", stop, [&](const OGRFeature& feature, const OGRGeometry& geometry) {
        if (number(feature, "CATCOV") == 1.0) merge(geometry);
    });
    if (!info.coverage.IsInit()) {
        for (const auto* name : {"DEPARE", "DRGARE", "LNDARE"}) {
            visitLayer(cell, name, stop, [&](const OGRFeature&, const OGRGeometry& geometry) { merge(geometry); });
        }
    }
    if (info.coverage.IsInit()) {
        const auto& bounds = info.coverage;
        info.longitude = (bounds.MinX + bounds.MaxX) * 0.5;
        if (bounds.MaxX - bounds.MinX > 180) info.longitude = std::remainder(info.longitude + 180, 360);
    }
    if (auto* layer = cell.GetLayerByName("DSID")) {
        layer->ResetReading();
        if (auto header = Feature(layer->GetNextFeature(), &OGRFeature::DestroyFeature)) {
            const int scale = header->GetFieldIndex("DSPM_CSCL");
            if (scale >= 0 && header->IsFieldSetAndNotNull(scale)) info.compilationScale = header->GetFieldAsDouble(scale);
        }
    }
    return info;
}

std::optional<long> integer(const OGRFeature& feature, const char* name) {
    const int index = feature.GetFieldIndex(name);
    if (index < 0 || !feature.IsFieldSetAndNotNull(index)) return std::nullopt;
    return feature.GetFieldAsInteger(index);
}

std::string text(const OGRFeature& feature, const char* name) {
    const int index = feature.GetFieldIndex(name);
    return index >= 0 && feature.IsFieldSetAndNotNull(index) ? feature.GetFieldAsString(index) : "";
}

// Sounding datum areas and the datum of every point in the cell.
class SoundingDatums {
public:
    SoundingDatums(GDALDataset& cell, std::string_view name, std::stop_token stop) {
        std::optional<long> sounding;
        if (auto* layer = cell.GetLayerByName("DSID")) {
            layer->ResetReading();
            if (const Feature header(layer->GetNextFeature(), &OGRFeature::DestroyFeature); header) {
                sounding = integer(*header, "DSPM_SDAT");
                info_.edition = text(*header, "DSID_EDTN") + "." + text(*header, "DSID_UPDN");
                if (const auto date = text(*header, "DSID_UADT"); !date.empty()) info_.edition += " " + date;
            }
        }
        // M_SDAT gives the sounding datum of an area where it differs from
        // DSPM_SDAT. VERDAT on other objects describes no sounding.
        std::vector<std::pair<VerticalDatum, Geometry>> areas;
        visitLayer(cell, "M_SDAT", stop, [&](const OGRFeature& feature, const OGRGeometry& geometry) {
            const auto code = integer(feature, "VERDAT");
            if (geometry.getDimension() != 2) return;
            areas.emplace_back(code ? VerticalDatum::s57(*code, std::string(name) + "#M_SDAT")
                                    : VerticalDatum::unknown(std::string(name) + "#M_SDAT"),
                               Geometry(geometry.clone()));
        });
        info_.areas = static_cast<std::uint32_t>(areas.size());
        // Without DSPM_SDAT, areas that agree on one datum name the cell's
        // datum only if they cover all of its data. Otherwise the cell's
        // datum stays unknown and each area keeps its own.
        auto fallback = VerticalDatum::unknown(std::string(name));
        if (!sounding && !areas.empty() &&
            std::ranges::all_of(areas, [&](const auto& area) { return area.first == areas.front().first; }) &&
            coverData(cell, areas, stop)) {
            fallback = areas.front().first;
        }
        info_.soundings.push_back(sounding ? VerticalDatum::s57(*sounding, name) : fallback);
        for (auto& [datum, geometry] : areas) {
            if (datum == info_.soundings.front()) continue;
            auto found = std::ranges::find(info_.soundings, datum);
            if (found == info_.soundings.end()) {
                if (info_.soundings.size() == maxDatums) continue;
                info_.soundings.push_back(datum);
                found = info_.soundings.end() - 1;
            }
            OGRPreparedGeometryUniquePtr index(OGRCreatePreparedGeometry(OGRGeometry::ToHandle(geometry.get())));
            areas_.push_back({static_cast<std::uint16_t>(found - info_.soundings.begin()), std::move(geometry),
                              std::move(index)});
        }
        // The charted depth surface blends every sounding of the cell, so it
        // has one datum only when the whole cell does.
        info_.depthRaster = areas_.empty() ? info_.soundings.front()
                                           : VerticalDatum::unknown(std::string(name) + "#mixed-sounding-datums");
    }

    [[nodiscard]] std::uint16_t at(double longitude, double latitude) const {
        if (areas_.empty()) return 0;
        OGRPoint point(longitude, latitude);
        for (const auto& area : areas_) {
            if (area.index ? OGRPreparedGeometryContains(area.index.get(), OGRGeometry::ToHandle(&point)) != 0
                           : area.geometry->Contains(&point)) {
                return area.datum;
            }
        }
        return 0;
    }

    [[nodiscard]] const EncReliefDatums& info() const { return info_; }

private:
    // Whether the areas cover the cell's data coverage (M_COVR, CATCOV 1).
    static bool coverData(GDALDataset& cell, const std::vector<std::pair<VerticalDatum, Geometry>>& areas,
                          std::stop_token stop) {
        const auto add = [](OGRMultiPolygon& target, const OGRGeometry& geometry) {
            const auto type = wkbFlatten(geometry.getGeometryType());
            if (type == wkbPolygon) target.addGeometry(&geometry);
            if (type == wkbMultiPolygon) {
                for (const auto* part : *geometry.toMultiPolygon()) target.addGeometry(part);
            }
        };
        OGRMultiPolygon data, datums;
        visitLayer(cell, "M_COVR", stop, [&](const OGRFeature& feature, const OGRGeometry& geometry) {
            if (number(feature, "CATCOV") == 1.0) add(data, geometry);
        });
        for (const auto& area : areas) add(datums, *area.second);
        if (data.IsEmpty() || datums.IsEmpty() || stop.stop_requested()) return false;
        const Geometry covered(data.UnionCascaded()), named(datums.UnionCascaded());
        if (!covered || !named) return false;
        const Geometry rest(covered->Difference(named.get()));
        if (!rest) return false;
        return rest->IsEmpty() ||
               OGR_G_Area(OGRGeometry::ToHandle(rest.get())) <= 1e-9 * OGR_G_Area(OGRGeometry::ToHandle(covered.get()));
    }

    struct Area {
        std::uint16_t datum;
        Geometry geometry;
        OGRPreparedGeometryUniquePtr index;
    };
    EncReliefDatums info_;
    std::vector<Area> areas_;
};

} // namespace

EncReliefDatums readEncSoundingDatums(GDALDataset& cell, std::string_view name, std::span<const Point> positions,
                                      std::vector<std::uint16_t>* indices) {
    const SoundingDatums datums(cell, name, {});
    if (indices) {
        indices->clear();
        for (const auto position : positions) indices->push_back(datums.at(position.x, position.y));
    }
    return datums.info();
}

namespace {

using CoveragePoint = std::array<double, 2>;

struct DirectedEdge {
    std::array<CoveragePoint, 2> endpoints;
    int weight;
};

class CoverageBoundary {
public:
    CoverageBoundary(GEOSContextHandle_t context, std::size_t coordinates, std::stop_token stop)
        : context_(context), stop_(stop) {
        edges_.reserve(coordinates);
    }

    bool add(const GEOSGeometry* geometry, int weight) {
        if (stop_.stop_requested() || GEOSisValid_r(context_, geometry) != 1) return false;
        return addPolygon(geometry, weight);
    }

    bool addCoverage(const GEOSGeometry* geometry, int weight, bool validCollection) {
        const auto type = GEOSGeomTypeId_r(context_, geometry);
        if (type == GEOS_POLYGON) return add(geometry, weight);
        if (type != GEOS_MULTIPOLYGON ||
            (validCollection && GEOSisValid_r(context_, geometry) != 1)) return false;
        const auto count = GEOSGetNumGeometries_r(context_, geometry);
        for (int i = 0; i < count; ++i) {
            const auto* part = GEOSGetGeometryN_r(context_, geometry, i);
            if (!part || stop_.stop_requested()) return false;
            if (!validCollection && GEOSisValid_r(context_, part) != 1) return false;
            if (!addPolygon(part, weight)) return false;
        }
        return count >= 0;
    }

    bool balanced() {
        if (stop_.stop_requested()) return false;
        std::ranges::sort(edges_, {}, &DirectedEdge::endpoints);
        for (std::size_t i = 0; i < edges_.size();) {
            const auto begin = i;
            int balance = 0;
            do {
                balance += edges_[i++].weight;
            } while (i < edges_.size() && edges_[begin].endpoints == edges_[i].endpoints);
            if (balance != 0) return false;
        }
        return !stop_.stop_requested();
    }

private:
    bool addPolygon(const GEOSGeometry* polygon, int weight) {
        const auto empty = GEOSisEmpty_r(context_, polygon);
        if (empty) return empty == 1;
        const auto* shell = GEOSGetExteriorRing_r(context_, polygon);
        const auto holes = GEOSGetNumInteriorRings_r(context_, polygon);
        if (!shell || holes < 0 || !addRing(shell, weight)) return false;
        for (int i = 0; i < holes; ++i) {
            const auto* hole = GEOSGetInteriorRingN_r(context_, polygon, i);
            if (!hole || !addRing(hole, -weight)) return false;
        }
        return true;
    }

    bool addRing(const GEOSGeometry* ring, int weight) {
        const auto* coordinates = GEOSGeom_getCoordSeq_r(context_, ring);
        unsigned count{};
        char counterclockwise{};
        if (!coordinates || !GEOSCoordSeq_getSize_r(context_, coordinates, &count) || count < 4 ||
            !GEOSCoordSeq_isCCW_r(context_, coordinates, &counterclockwise)) return false;
        if (!counterclockwise) weight = -weight;
        CoveragePoint previous{};
        for (unsigned i = 0; i < count; ++i) {
            CoveragePoint current{};
            if ((i % 1024 == 0 && stop_.stop_requested()) ||
                !GEOSCoordSeq_getXY_r(context_, coordinates, i, &current[0], &current[1]) ||
                !std::isfinite(current[0]) || !std::isfinite(current[1])) return false;
            if (i != 0 && previous != current) {
                // Numeric coordinate equality treats positive and negative zero alike.
                if (previous < current) edges_.push_back({{previous, current}, weight});
                else edges_.push_back({{current, previous}, -weight});
            }
            previous = current;
        }
        return true;
    }

    GEOSContextHandle_t context_;
    std::stop_token stop_;
    std::vector<DirectedEdge> edges_;
};

} // namespace

std::unique_ptr<OGRGeometry> tryUnionEncReliefCoverage(const OGRMultiPolygon& polygons, std::stop_token stop,
                                                      const ResourceManager* resources) {
    constexpr std::size_t minimumCoordinates = 24'000;
    constexpr std::size_t maximumCoordinates = 512'000;
    constexpr std::size_t coordinateBytes = 2 * sizeof(double);
    const auto wkbBytes = polygons.WkbSize();
    if (polygons.getNumGeometries() < 2 || stop.stop_requested() || wkbBytes < minimumCoordinates * coordinateBytes) {
        return {};
    }
    const auto estimatedCoordinates = std::min(maximumCoordinates, wkbBytes / coordinateBytes);
    if (wkbBytes > maximumCoordinates * (coordinateBytes + sizeof(std::uint32_t))) return {};
    ResourceReservation scratch;
    if (resources) {
        // Both directed-edge lists plus the additional GEOS coverage geometry.
        const auto bytes = estimatedCoordinates * (2 * sizeof(DirectedEdge) + 4 * coordinateBytes);
        auto reservation = resources->tryReserve(ResourceKind::topology, bytes);
        if (!reservation) return {};
        scratch = std::move(*reservation);
    }

    const std::unique_ptr<GEOSContextHandle_HS, decltype(&GEOS_finish_r)> context(GEOS_init_r(), GEOS_finish_r);
    if (!context) return {};
    const auto destroy = [&](GEOSGeometry* geometry) { GEOSGeom_destroy_r(context.get(), geometry); };
    using GeosGeometry = std::unique_ptr<GEOSGeometry, decltype(destroy)>;
    const GeosGeometry input(polygons.exportToGEOS(context.get()), destroy);
    if (!input || stop.stop_requested()) return {};
    const int size = GEOSGetNumCoordinates_r(context.get(), input.get());
    if (size < static_cast<int>(minimumCoordinates) || size > static_cast<int>(maximumCoordinates)) return {};

    // Check each member before asking GEOS to union the coverage.
    CoverageBoundary boundary(context.get(), 2 * static_cast<std::size_t>(size), stop);
    if (!boundary.addCoverage(input.get(), 1, false) || stop.stop_requested()) return {};
    const GeosGeometry candidate(GEOSCoverageUnion_r(context.get(), input.get()), destroy);
    if (!candidate || stop.stop_requested()) return {};
    const int candidateSize = GEOSGetNumCoordinates_r(context.get(), candidate.get());
    if (candidateSize <= 0 || candidateSize > size) return {};

    // A valid polygon's oriented shell and holes encode its interior by
    // their winding number. Equal directed boundaries give equal winding
    // everywhere off those edges. Subtract the valid candidate's boundary
    // from the sum of the validated inputs: a zero balance proves that the
    // candidate covers each input, preserves holes and introduces no overlap.
    // Unmatched edges, including differently noded ones, take the general
    // overlay path without rounding coordinates or trusting chart topology.
    if (!boundary.addCoverage(candidate.get(), -1, true) || !boundary.balanced()) return {};
    return Geometry(OGRGeometryFactory::createFromGEOS(context.get(), candidate.get()));
}

namespace {

Point projectedPosition(double longitude, double latitude, double referenceLongitude) {
    if (!std::isfinite(latitude) || std::abs(latitude) > 90) {
        const auto invalid = std::numeric_limits<double>::quiet_NaN();
        return {invalid, invalid};
    }
    return mercator(referenceLongitude + std::remainder(longitude - referenceLongitude, 360.0), latitude);
}

void collectProjectedPolygon(OGRMultiPolygon& output, const OGRGeometry& geometry, double longitude,
                             std::stop_token stop) {
    if (stop.stop_requested() || geometry.IsEmpty()) return;
    const auto type = wkbFlatten(geometry.getGeometryType());
    if (type == wkbMultiPolygon || type == wkbGeometryCollection) {
        for (const auto* part : *geometry.toGeometryCollection()) {
            collectProjectedPolygon(output, *part, longitude, stop);
        }
        return;
    }
    if (type != wkbPolygon) return;
    const auto& polygon = *geometry.toPolygon();
    if (!polygon.getExteriorRing()) return;
    auto projected = std::make_unique<OGRPolygon>();
    const auto append = [&](const OGRLinearRing& ring) {
        auto path = std::make_unique<OGRLinearRing>();
        for (int i = 0; i < ring.getNumPoints(); ++i) {
            if (stop.stop_requested()) return false;
            const auto point = projectedPosition(ring.getX(i), ring.getY(i), longitude);
            if (!std::isfinite(point.x) || !std::isfinite(point.y)) return false;
            path->addPoint(point.x, point.y);
        }
        path->closeRings();
        return path->getNumPoints() >= 4 && projected->addRingDirectly(path.release()) == OGRERR_NONE;
    };
    if (!append(*polygon.getExteriorRing())) return;
    for (int i = 0; i < polygon.getNumInteriorRings(); ++i) {
        if (!append(*polygon.getInteriorRing(i))) return;
    }
    output.addGeometryDirectly(projected.release());
}

Geometry mergePolygons(const OGRMultiPolygon& polygons, std::stop_token stop, const ResourceManager* resources) {
    if (polygons.getNumGeometries() == 1) return Geometry(polygons.getGeometryRef(0)->clone());
    if (auto merged = tryUnionEncReliefCoverage(polygons, stop, resources)) return merged;
    return stop.stop_requested() ? Geometry{} : Geometry(polygons.UnionCascaded());
}

std::vector<unsigned char> encodePolygon(const Geometry& polygon, std::stop_token stop) {
    if (!polygon || polygon->IsEmpty() || !polygon->IsValid() || polygon->WkbSize() > maxPolygonBytes ||
        stop.stop_requested()) return {};
    std::vector<unsigned char> encoded(polygon->WkbSize());
    if (polygon->exportToWkb(wkbNDR, encoded.data()) != OGRERR_NONE) return {};
    return encoded;
}

Geometry collectCoverage(GDALDataset& cell, double longitude, std::stop_token stop,
                         const ResourceManager* resources) {
    OGRMultiPolygon included, excluded;
    visitLayer(cell, "M_COVR", stop, [&](const OGRFeature& feature, const OGRGeometry& geometry) {
        const auto category = number(feature, "CATCOV");
        if (category == 1.0) collectProjectedPolygon(included, geometry, longitude, stop);
        if (category == 2.0) collectProjectedPolygon(excluded, geometry, longitude, stop);
    });
    if (stop.stop_requested() || included.IsEmpty()) return {};

    // Never infer an overlap mask from chart bounds. Subtract actual encoded
    // no-data areas so a coarser chart can still fill holes in finer coverage.
    auto coverage = mergePolygons(included, stop, resources);
    if (!coverage || stop.stop_requested()) return {};
    if (!excluded.IsEmpty()) {
        auto noData = mergePolygons(excluded, stop, resources);
        if (!noData) return {};
        coverage.reset(coverage->Difference(noData.get()));
    }
    return coverage;
}

Geometry collectSurface(GDALDataset& cell, std::initializer_list<const char*> layers, double longitude,
                        const Geometry& coverage, std::stop_token stop, const ResourceManager* resources) {
    OGRMultiPolygon polygons;
    for (const auto* layer : layers) {
        visitLayer(cell, layer, stop, [&](const OGRFeature&, const OGRGeometry& geometry) {
            collectProjectedPolygon(polygons, geometry, longitude, stop);
        });
    }
    if (stop.stop_requested() || polygons.IsEmpty()) return {};
    auto surface = mergePolygons(polygons, stop, resources);
    if (surface && coverage && coverage->IsValid() && !stop.stop_requested()) {
        surface.reset(surface->Intersection(coverage.get()));
    }
    return surface;
}

bool usableSounding(const OGRFeature& feature, bool hazard) {
    const int index = feature.GetFieldIndex("QUASOU");
    if (index < 0 || !feature.IsFieldSetAndNotNull(index)) return true;
    for (auto code = feature.GetFieldAsStringList(index); code && *code; ++code) {
        const std::string_view value = *code;
        if (value == "2" || value == "5" ||
            (hazard && (value == "3" || value == "4" || value == "7" || value == "8" || value == "9"))) {
            return false;
        }
    }
    return true;
}

class Observations {
public:
    Observations(EncReliefObservations& data, double referenceLongitude, const SoundingDatums& datums,
                 std::stop_token stop)
        : data_(data), referenceLongitude_(referenceLongitude), datums_(datums), stop_(stop) {}

    void geometry(const OGRGeometry& geometry, ReliefControlKind kind,
                  std::optional<double> elevation = std::nullopt) {
        if (stop_.stop_requested() || geometry.IsEmpty()) return;
        switch (wkbFlatten(geometry.getGeometryType())) {
        case wkbPoint: {
            const auto& point = *geometry.toPoint();
            if (elevation || point.Is3D()) {
                add(project(point.getX(), point.getY()), elevation.value_or(-point.getZ()), kind,
                    datums_.at(point.getX(), point.getY()));
            }
            break;
        }
        case wkbLineString:
            if (elevation) contour(*geometry.toLineString(), kind, *elevation);
            break;
        case wkbMultiLineString:
        case wkbMultiPoint:
        case wkbGeometryCollection:
            for (const auto* part : *geometry.toGeometryCollection()) {
                this->geometry(*part, kind, elevation);
            }
            break;
        default:
            break;
        }
    }

    void shoreline(const OGRGeometry& geometry) {
        if (stop_.stop_requested() || geometry.IsEmpty()) return;
        const auto addLine = [&](const OGRLineString& boundary) {
            segments(boundary, [&](Point start, Point end, double, double) {
                if (data_.shorelines.size() < maxContourSegments) {
                    data_.shorelines.push_back({start, end, 0.0F});
                }
            });
        };
        switch (wkbFlatten(geometry.getGeometryType())) {
        case wkbLineString:
            addLine(*geometry.toLineString());
            break;
        case wkbPolygon: {
            const auto& polygon = *geometry.toPolygon();
            if (const auto* outer = polygon.getExteriorRing()) addLine(*outer);
            for (int i = 0; i < polygon.getNumInteriorRings(); ++i) {
                addLine(*polygon.getInteriorRing(i));
            }
            break;
        }
        case wkbMultiLineString:
        case wkbMultiPolygon:
        case wkbGeometryCollection:
            for (const auto* part : *geometry.toGeometryCollection()) shoreline(*part);
            break;
        default:
            break;
        }
    }

private:
    Point project(double longitude, double latitude) const {
        return projectedPosition(longitude, latitude, referenceLongitude_);
    }

    void add(Point position, double elevation, ReliefControlKind kind, std::uint16_t datum) {
        if (data_.controls.size() >= maxControls || !std::isfinite(position.x) || !std::isfinite(position.y) ||
            !std::isfinite(elevation) || std::abs(elevation) > 12'000) return;
        data_.controls.push_back({position, static_cast<float>(elevation), kind, datum});
    }

    template<class Visitor>
    void segments(const OGRLineString& line, Visitor visitor) {
        if (line.getNumPoints() == 0) return;
        Point start = project(line.getX(0), line.getY(0));
        for (int i = 1; i < line.getNumPoints() && !stop_.stop_requested(); ++i) {
            Point end = project(line.getX(i), line.getY(i));
            if (std::isfinite(start.x) && std::isfinite(end.x)) {
                end.x = start.x + std::remainder(end.x - start.x, worldWidth);
            }
            const double length = std::hypot(end.x - start.x, end.y - start.y);
            if (std::isfinite(length) && length > 0) {
                visitor(start, end, line.getY(i), length);
            }
            start = end;
        }
    }

    void contour(const OGRLineString& line, ReliefControlKind kind, double elevation) {
        if (line.getNumPoints() == 0) return;
        // A contour keeps the sounding datum of where it starts.
        const auto datum = datums_.at(line.getX(0), line.getY(0));
        add(project(line.getX(0), line.getY(0)), elevation, kind, datum);
        segments(line, [&](Point start, Point end, double latitude, double length) {
            constexpr double sampleSpacing = 8.0;
            latitude = std::clamp(latitude, -maximumLatitude, maximumLatitude);
            const double groundLength = length * std::cos(latitude * (std::numbers::pi / 180.0));
            const double step = sampleSpacing / groundLength;
            for (double fraction = step;
                 fraction < 1 && data_.controls.size() < maxControls && !stop_.stop_requested(); fraction += step) {
                add({std::lerp(start.x, end.x, fraction), std::lerp(start.y, end.y, fraction)}, elevation, kind,
                    datum);
            }
            add(end, elevation, kind, datum);
        });
    }

    EncReliefObservations& data_;
    double referenceLongitude_;
    const SoundingDatums& datums_;
    std::stop_token stop_;
};

void collectHazards(GDALDataset& cell, Observations& observations, std::stop_token stop) {
    for (const auto* layer : {"UWTROC", "WRECKS", "OBSTRN", "MARCUL", "FSHFAC", "PONTON", "FLODOC",
                              "HULKES", "PILPNT", "PYLONS", "PIPSOL", "CBLSUB"}) {
        visitLayer(cell, layer, stop, [&](const OGRFeature& feature, const OGRGeometry& geometry) {
            const auto depth = number(feature, "VALSOU");
            if (!depth || !usableSounding(feature, true) || number(feature, "CONDTN") == 5.0 ||
                number(feature, "WATLEV") == 2.0 || number(feature, "BURDEP").value_or(0) > 0) return;
            if (geometry.getDimension() == 0) {
                observations.geometry(geometry, ReliefControlKind::depthLimit, -*depth);
            } else if (wkbFlatten(geometry.getGeometryType()) == wkbLineString) {
                const auto& line = *geometry.toLineString();
                OGRPoint middle;
                line.Value(line.get_Length() * 0.5, &middle);
                observations.geometry(middle, ReliefControlKind::depthLimit, -*depth);
            } else {
                // VALSOU on an area identifies its least depth, rather
                // than a depth measurement at every vertex.
                Geometry center(OGRGeometry::FromHandle(OGR_G_PointOnSurface(
                    OGRGeometry::ToHandle(const_cast<OGRGeometry*>(&geometry)))));
                if (center) observations.geometry(*center, ReliefControlKind::depthLimit, -*depth);
            }
        });
    }
}

void collectObservations(GDALDataset& cell, const CellInfo& info, const SoundingDatums& datums,
                         EncReliefObservations& data, std::stop_token stop) {
    Observations observations(data, info.longitude, datums, stop);
    // Record discrete soundings and least depths before filling the control
    // budget with samples along contour lines.
    visitLayer(cell, "SOUNDG", stop, [&](const OGRFeature& feature, const OGRGeometry& geometry) {
        if (usableSounding(feature, false)) observations.geometry(geometry, ReliefControlKind::depth);
    });
    collectHazards(cell, observations, stop);

    visitLayer(cell, "COALNE", stop, [&](const OGRFeature&, const OGRGeometry& geometry) {
        observations.shoreline(geometry);
    });
    visitLayer(cell, "SLCONS", stop, [&](const OGRFeature& feature, const OGRGeometry& geometry) {
        // Submerged, drying, awash and floating structures lie within
        // charted water and should not impose a zero-height coastline.
        const auto waterLevel = number(feature, "WATLEV");
        if (waterLevel == 3 || waterLevel == 4 || waterLevel == 5 || waterLevel == 7) return;
        observations.shoreline(geometry);
    });
    visitLayer(cell, "DEPCNT", stop, [&](const OGRFeature& feature, const OGRGeometry& geometry) {
        if (const auto depth = number(feature, "VALDCO")) observations.geometry(geometry, ReliefControlKind::depth, -*depth);
    });
}

std::optional<double> encProjection(const CellInfo& info, OGRSpatialReference& target) {
    const auto& coverage = info.coverage;
    // Match Experiment 1's projection origin. For very wide cells, retain
    // the ENC observations without allocating a continent-sized detail grid.
    if (!coverage.IsInit() || coverage.MaxX - coverage.MinX > 4.0 || coverage.MaxY - coverage.MinY > 4.0) {
        return std::nullopt;
    }
    OGRSpatialReference source;
    if (source.SetWellKnownGeogCS("WGS84") != OGRERR_NONE || target.SetWellKnownGeogCS("WGS84") != OGRERR_NONE ||
        target.SetAE((coverage.MinY + coverage.MaxY) * 0.5, info.longitude, 0, 0) != OGRERR_NONE) {
        return std::nullopt;
    }
    source.SetAxisMappingStrategy(OAMS_TRADITIONAL_GIS_ORDER);
    target.SetAxisMappingStrategy(OAMS_TRADITIONAL_GIS_ORDER);
    Transform transform(OGRCreateCoordinateTransformation(&source, &target), &OCTDestroyCoordinateTransformation);
    Bounds extent;
    if (!transform || !transform->TransformBounds(coverage.MinX, coverage.MinY, coverage.MaxX, coverage.MaxY,
                                                    &extent.west, &extent.south, &extent.east, &extent.north, 21) ||
        !extent.valid()) return std::nullopt;
    const auto wanted = std::clamp(info.compilationScale * 0.00028, harbor::minGridMeters, 8.0);
    const auto step = std::max(wanted, std::ceil(std::max(extent.east - extent.west, extent.north - extent.south) /
                                                (maxGridSide - 4)));
    return step <= harbor::maxGridMeters ? std::optional{step} : std::nullopt;
}

struct RasterGrid {
    Point origin;
    double step;
    int width;
    int height;

    [[nodiscard]] double column(double x) const { return (x - origin.x) / step; }
    [[nodiscard]] double row(double z) const { return (z - origin.y) / step; }
    [[nodiscard]] std::size_t index(int x, int y) const { return static_cast<std::size_t>(y) * width + x; }
    [[nodiscard]] std::size_t size() const { return static_cast<std::size_t>(width) * height; }
};

bool writeBathymetry(const harbor::Mesh& mesh, const OGRSpatialReference& reference, const fs::path& path,
                     double step, std::stop_token stop) {
    const auto code = harbor::materialCode(harbor::VertexMaterial::water);
    Bounds extent;
    for (const auto& vertex : mesh.vertices) {
        if (vertex.material == code) extent.include({vertex.x, vertex.z});
    }
    if (!extent.valid()) return false;
    const RasterGrid grid{{extent.west, extent.south}, step,
                          static_cast<int>(std::ceil((extent.east - extent.west) / step)) + 1,
                          static_cast<int>(std::ceil((extent.north - extent.south) / step)) + 1};
    if (grid.width <= 0 || grid.height <= 0 || grid.width > maxGridSide || grid.height > maxGridSide) return false;

    std::vector<float> heights(grid.size(), noData);
    bool found = false;
    for (std::size_t i = 0; i < mesh.indices.size(); i += 3) {
        if (stop.stop_requested()) return false;
        const auto& a = mesh.vertices[mesh.indices[i]];
        const auto& b = mesh.vertices[mesh.indices[i + 1]];
        const auto& c = mesh.vertices[mesh.indices[i + 2]];
        if (a.material != code || b.material != code || c.material != code) continue;

        const double abx = b.x - a.x, abz = b.z - a.z;
        const double acx = c.x - a.x, acz = c.z - a.z;
        const double area = abx * acz - abz * acx;
        if (std::abs(area) < 1e-6) continue;
        const auto [minX, maxX] = std::minmax({a.x, b.x, c.x});
        const auto [minZ, maxZ] = std::minmax({a.z, b.z, c.z});
        const int x0 = std::max(0, static_cast<int>(std::floor(grid.column(minX))));
        const int x1 = std::min(grid.width - 1, static_cast<int>(std::ceil(grid.column(maxX))));
        const int y0 = std::max(0, static_cast<int>(std::floor(grid.row(minZ))));
        const int y1 = std::min(grid.height - 1, static_cast<int>(std::ceil(grid.row(maxZ))));
        for (int y = y0; y <= y1; ++y) {
            for (int x = x0; x <= x1; ++x) {
                const auto index = grid.index(x, y);
                const double dx = grid.origin.x + x * step - a.x;
                const double dz = grid.origin.y + y * step - a.z;
                const double wb = (dx * acz - dz * acx) / area;
                const double wc = (abx * dz - abz * dx) / area;
                constexpr double tolerance = 1e-5;
                if (wb < -tolerance || wc < -tolerance || wb + wc > 1 + tolerance) continue;
                const auto elevation = static_cast<float>(a.y + wb * (b.y - a.y) + wc * (c.y - a.y));
                heights[index] = std::max(heights[index], elevation);
                found = true;
            }
        }
    }
    if (!found || stop.stop_requested()) return false;

    auto* driver = GetGDALDriverManager()->GetDriverByName("GTiff");
    if (!driver) throw std::runtime_error("GeoTIFF driver for ENC relief is unavailable");
    const char* options[] = {"COMPRESS=DEFLATE", "PREDICTOR=3", nullptr};
    Dataset raster(driver->Create(path.c_str(), grid.width, grid.height, 1, GDT_Float32, options), &GDALClose);
    double transform[] = {grid.origin.x - step * 0.5, step, 0, -grid.origin.y + step * 0.5, 0, -step};
    auto* band = raster ? raster->GetRasterBand(1) : nullptr;
    if (!band || raster->SetSpatialRef(&reference) != CE_None || raster->SetGeoTransform(transform) != CE_None ||
        band->SetUnitType("m") != CE_None || band->SetNoDataValue(noData) != CE_None ||
        band->RasterIO(GF_Write, 0, 0, grid.width, grid.height, heights.data(), grid.width, grid.height,
                       GDT_Float32, 0, 0, nullptr) != CE_None) {
        throw std::runtime_error("Cannot write ENC relief raster");
    }
    CPLErrorReset();
    raster.reset();
    if (CPLGetLastErrorType() >= CE_Failure) throw std::runtime_error("Cannot close ENC relief raster");
    return true;
}

bool validPosition(Point point) {
    return std::abs(point.x) <= worldWidth * 2 && std::abs(point.y) <= worldWidth;
}

struct ObservationsHeader {
    std::array<char, 8> magic;
    std::uint8_t hasDepth;
    std::uint32_t controls, shorelines, coverageBytes, landBytes, waterBytes;
    std::uint32_t datumRegions, datumRegionBytes;
};
constexpr std::size_t headerBytes = 8 + 1 + 7 * sizeof(std::uint32_t);
constexpr std::size_t controlBytes = sizeof(Point) + sizeof(float) + 2 + sizeof(std::uint32_t);
constexpr std::size_t segmentBytes = 2 * sizeof(Point);
constexpr std::size_t maxObservationBytes = headerBytes + sizeof(std::uint64_t) * 2 + maxControls * controlBytes +
                                            maxContourSegments * segmentBytes + 3ULL * maxPolygonBytes +
                                            maxDatumRegionBytes + 4096;
constexpr std::size_t datumHeaderBytes = sizeof(std::uint64_t) + sizeof(std::uint32_t) + sizeof(std::uint16_t);

class Bytes {
public:
    explicit Bytes(std::span<const std::uint8_t> bytes) : bytes_(bytes) {}

    template<class T>
    T take() {
        T value{};
        std::memcpy(&value, take(sizeof(T)).data(), sizeof(T));
        return value;
    }

    std::span<const std::uint8_t> take(std::size_t size) {
        if (size > bytes_.size()) throw std::runtime_error("Truncated ENC relief observations");
        const auto result = bytes_.first(size);
        bytes_ = bytes_.subspan(size);
        return result;
    }

    [[nodiscard]] std::size_t remaining() const { return bytes_.size(); }

private:
    std::span<const std::uint8_t> bytes_;
};

std::optional<ObservationsHeader> parseHeader(Bytes& input) {
    ObservationsHeader header{};
    header.magic = input.take<std::array<char, 8>>();
    header.hasDepth = input.take<std::uint8_t>();
    header.controls = input.take<std::uint32_t>();
    header.shorelines = input.take<std::uint32_t>();
    header.coverageBytes = input.take<std::uint32_t>();
    header.landBytes = input.take<std::uint32_t>();
    header.waterBytes = input.take<std::uint32_t>();
    header.datumRegions = input.take<std::uint32_t>();
    header.datumRegionBytes = input.take<std::uint32_t>();
    if (header.magic != cacheMagic || header.hasDepth > 1 ||
        header.controls > maxControls || header.shorelines > maxContourSegments ||
        header.coverageBytes > maxPolygonBytes || header.landBytes > maxPolygonBytes ||
        header.waterBytes > maxPolygonBytes || header.datumRegions > maxDatumRegions ||
        header.datumRegionBytes < header.datumRegions * datumHeaderBytes ||
        header.datumRegionBytes > maxDatumRegionBytes) {
        return std::nullopt;
    }
    return header;
}

std::uint64_t recordBytes(const ObservationsHeader& header) {
    return std::uint64_t{header.controls} * controlBytes + std::uint64_t{header.shorelines} * segmentBytes +
           header.coverageBytes + header.landBytes + header.waterBytes + header.datumRegionBytes;
}

EncReliefObservations readObservations(const fs::path& file, const ResourceManager* resources) {
    ResourceReservation compressed;
    if (resources) {
        const auto size = fs::file_size(file);
        if (size > maxObservationBytes) throw std::runtime_error("Oversized ENC relief observations");
        auto charge = resources->tryReserve(ResourceKind::decompression, size);
        if (!charge) throw ResourcePressure("Compressed ENC relief observations");
        compressed = std::move(*charge);
    }
    const auto bytes = readWholeFile(file, maxObservationBytes);
    Bytes input(bytes);
    const auto header = parseHeader(input);
    if (!header) throw std::runtime_error("Unsupported ENC relief observations");
    const auto size = input.take<std::uint64_t>();
    if (input.remaining() < sizeof(std::uint64_t) || size != recordBytes(*header)) {
        throw std::runtime_error("Invalid ENC relief observations");
    }
    const auto frame = input.take(input.remaining() - sizeof(std::uint64_t));
    Xxh64 checksum;
    checksum.add(bytes.data(), bytes.size() - sizeof(std::uint64_t));
    if (input.take<std::uint64_t>() != checksum.value()) {
        throw std::runtime_error("ENC relief observations checksum mismatch");
    }
    ResourceReservation decoded;
    if (resources) {
        const auto resident = std::uint64_t{header->controls} * sizeof(ReliefControl) +
            std::uint64_t{header->shorelines} * sizeof(ReliefContourSegment) +
            header->coverageBytes + header->landBytes + header->waterBytes + header->datumRegionBytes +
            std::uint64_t{header->datumRegions} * sizeof(ReliefDatumRegionStorage);
        auto charge = resources->tryReserve(ResourceKind::decompression, size + resident);
        if (!charge) throw ResourcePressure("Decoded ENC relief observations");
        decoded = std::move(*charge);
    }
    const auto records = zstdDecompress(frame, static_cast<std::size_t>(size));

    Bytes body(records);
    EncReliefObservations result;
    result.controls.reserve(header->controls);
    for (std::uint32_t i = 0; i < header->controls; ++i) {
        ReliefControl control{};
        control.position = body.take<Point>();
        control.elevation = body.take<float>();
        const auto kind = body.take<std::uint8_t>();
        control.datum = body.take<std::uint8_t>();
        control.sourceOrdinal = body.take<std::uint32_t>();
        if (!validPosition(control.position) || !(std::abs(control.elevation) <= 12'000) ||
            kind > static_cast<std::uint8_t>(ReliefControlKind::landElevation) || control.datum >= maxDatums) {
            throw std::runtime_error("Invalid ENC relief observation");
        }
        control.kind = static_cast<ReliefControlKind>(kind);
        result.controls.push_back(control);
    }
    result.shorelines.reserve(header->shorelines);
    for (std::uint32_t i = 0; i < header->shorelines; ++i) {
        ReliefContourSegment segment{};
        segment.start = body.take<Point>();
        segment.end = body.take<Point>();
        if (!validPosition(segment.start) || !validPosition(segment.end)) {
            throw std::runtime_error("Invalid ENC relief shoreline");
        }
        result.shorelines.push_back(segment);
    }
    for (auto [target, size] : {std::pair{&result.coverageWkb, header->coverageBytes},
                                std::pair{&result.landWkb, header->landBytes},
                                std::pair{&result.waterWkb, header->waterBytes}}) {
        const auto polygon = body.take(size);
        target->assign(polygon.begin(), polygon.end());
    }
    result.datumRegions.reserve(header->datumRegions);
    for (std::uint32_t i = 0; i < header->datumRegions; ++i) {
        const auto ordinal = body.take<std::uint64_t>();
        const auto datumBytes = body.take<std::uint16_t>();
        const auto polygonBytes = body.take<std::uint32_t>();
        if (datumBytes > maxDatumIdentifier || polygonBytes == 0 || polygonBytes > maxPolygonBytes) {
            throw std::runtime_error("Invalid ENC relief datum region");
        }
        const auto datum = body.take(datumBytes);
        const auto polygon = body.take(polygonBytes);
        result.datumRegions.push_back({{polygon.begin(), polygon.end()},
            VerticalDatum{std::string(datum.begin(), datum.end())}, ordinal});
    }
    if (body.remaining() != 0) throw std::runtime_error("Unexpected ENC relief observations");
    return result;
}

// The datums, as text: a short file read without the observations.
void saveDatums(const fs::path& bundle, const EncReliefDatums& datums) {
    std::string text = "edition " + datums.edition + "\nareas " + std::to_string(datums.areas) +
                       "\nraster " + datums.depthRaster.id + "\n";
    for (const auto& datum : datums.soundings) text += "sounding " + datum.id + "\n";
    for (const auto& datum : datums.depthSurfaces) text += "surface " + datum.id + "\n";
    const std::span bytes(reinterpret_cast<const std::uint8_t*>(text.data()), text.size());
    publishFile(bundle / "datums", {bytes});
}

std::optional<EncReliefDatums> readDatums(const fs::path& bundle) {
    std::ifstream input(bundle / "datums");
    EncReliefDatums datums;
    std::string line;
    while (std::getline(input, line)) {
        const auto space = line.find(' ');
        if (space == std::string::npos || line.size() > 512) return std::nullopt;
        const auto key = line.substr(0, space);
        auto value = line.substr(space + 1);
        if (key == "edition") datums.edition = std::move(value);
        else if (key == "areas") datums.areas = static_cast<std::uint32_t>(std::strtoul(value.c_str(), nullptr, 10));
        else if (key == "raster") datums.depthRaster = {std::move(value)};
        else if (key == "sounding" && datums.soundings.size() < maxDatums) datums.soundings.push_back({std::move(value)});
        else if (key == "surface" && !value.empty() && datums.depthSurfaces.size() < maxDatums) {
            datums.depthSurfaces.push_back({std::move(value)});
        }
        else return std::nullopt;
    }
    if (datums.soundings.empty() || datums.depthRaster.id.empty()) return std::nullopt;
    return datums;
}

ReliefRaster depthRaster(const fs::path& path, const VerticalDatum& datum, std::string_view edition,
                         std::string_view cell) {
    std::error_code error;
    auto identity = std::to_string(fs::file_size(path, error));
    return {path, false, ReliefRasterKind::encDepth, datum,
            std::string(cell) + " " + std::string(edition), std::move(identity)};
}

// Reads only the header; observations load on first use.
std::optional<EncReliefData> probeCache(const fs::path& bundle, std::string_view cell) {
    const auto file = bundle / "observations";
    std::array<std::uint8_t, headerBytes> bytes{};
    std::ifstream stream(file, std::ios::binary);
    if (!stream.read(reinterpret_cast<char*>(bytes.data()), bytes.size())) return std::nullopt;
    Bytes input(bytes);
    const auto header = parseHeader(input);
    if (!header) return std::nullopt;
    std::error_code error;
    const auto size = fs::file_size(file, error);
    if (error || size <= headerBytes + 2 * sizeof(std::uint64_t)) return std::nullopt;
    const auto datums = readDatums(bundle);
    if (!datums) return std::nullopt;
    auto data = EncReliefData::stored(file);
    data.datums = *datums;
    if (!datums->depthSurfaces.empty()) {
        if (!header->hasDepth) return std::nullopt;
        for (std::size_t i = 0; i < datums->depthSurfaces.size(); ++i) {
            const auto path = bundle / ("depth-" + std::to_string(i) + ".tif");
            const auto support = harbor::chartedWaterFootprint(path);
            const auto size = fs::file_size(support, error);
            if (error || size == 0 || size > maxPolygonBytes || !fs::is_regular_file(path, error)) return std::nullopt;
            auto raster = depthRaster(path, datums->depthSurfaces[i], datums->edition, cell);
            raster.footprint = support;
            raster.identity += ':' + std::to_string(size);
            data.rasters.push_back(std::move(raster));
        }
    } else if (header->hasDepth) {
        const auto path = bundle / "depth.tif";
        if (!fs::is_regular_file(path, error)) return std::nullopt;
        data.rasters.push_back(depthRaster(path, datums->depthRaster, datums->edition, cell));
    }
    markCacheEntryUsed(bundle);
    return data;
}

template<class T>
void append(std::vector<std::uint8_t>& output, const T& value) {
    const auto* bytes = reinterpret_cast<const std::uint8_t*>(&value);
    output.insert(output.end(), bytes, bytes + sizeof(T));
}

bool saveObservations(const fs::path& bundle, const EncReliefObservations& data, bool hasDepth,
                      std::stop_token stop) {
    if (data.datumRegions.size() > maxDatumRegions) throw ResourcePressure("Too many ENC relief datum regions");
    std::size_t datumRegionBytes = 0;
    for (const auto& region : data.datumRegions) {
        if (stop.stop_requested()) return false;
        if (region.wkb.empty() || region.wkb.size() > maxPolygonBytes ||
            region.datum.id.size() > maxDatumIdentifier) {
            throw ResourcePressure("ENC relief datum region exceeds storage bounds");
        }
        datumRegionBytes += datumHeaderBytes + region.datum.id.size() + region.wkb.size();
        if (datumRegionBytes > maxDatumRegionBytes) throw ResourcePressure("ENC relief datum regions exceed storage bounds");
    }
    std::vector<std::uint8_t> header;
    append(header, cacheMagic);
    append(header, static_cast<std::uint8_t>(hasDepth));
    for (const auto count : {data.controls.size(), data.shorelines.size(), data.coverageWkb.size(),
                             data.landWkb.size(), data.waterWkb.size(), data.datumRegions.size(), datumRegionBytes}) {
        append(header, static_cast<std::uint32_t>(count));
    }
    std::vector<std::uint8_t> records;
    records.reserve(data.controls.size() * controlBytes + data.shorelines.size() * segmentBytes +
                    data.coverageWkb.size() + data.landWkb.size() + data.waterWkb.size() + datumRegionBytes);
    for (const auto& control : data.controls) {
        if (stop.stop_requested()) return false;
        append(records, control.position);
        append(records, control.elevation);
        append(records, static_cast<std::uint8_t>(control.kind));
        append(records, static_cast<std::uint8_t>(control.datum));
        append(records, control.sourceOrdinal);
    }
    for (const auto& segment : data.shorelines) {
        if (stop.stop_requested()) return false;
        append(records, segment.start);
        append(records, segment.end);
    }
    for (const auto* polygon : {&data.coverageWkb, &data.landWkb, &data.waterWkb}) {
        records.insert(records.end(), polygon->begin(), polygon->end());
    }
    for (const auto& region : data.datumRegions) {
        if (stop.stop_requested()) return false;
        append(records, region.sourceOrdinal);
        append(records, static_cast<std::uint16_t>(region.datum.id.size()));
        append(records, static_cast<std::uint32_t>(region.wkb.size()));
        records.insert(records.end(), region.datum.id.begin(), region.datum.id.end());
        records.insert(records.end(), region.wkb.begin(), region.wkb.end());
    }
    append(header, static_cast<std::uint64_t>(records.size()));
    const auto frame = zstdCompress(records);
    Xxh64 checksum;
    checksum.add(header.data(), header.size());
    checksum.add(frame.data(), frame.size());
    const auto trailer = checksum.value();
    publishFile(bundle / "observations",
                {header, frame, std::span(reinterpret_cast<const std::uint8_t*>(&trailer), sizeof(trailer))});
    return true;
}

fs::path prepareSource(const fs::path& privateDirectory, std::string_view name, const EncSource& source,
                       const std::vector<fs::path>& files, bool loose, std::stop_token stop) {
    if (loose) {
        // Stage the base cell and updates together so both the observations
        // and the terrain are read from the same edition of the source.
        for (const auto& file : files) {
            if (stop.stop_requested()) return {};
            fs::copy_file(file, privateDirectory / file.filename());
        }
        return privateDirectory / source.path.filename();
    }
    const auto paths = listEncArchiveCells(source.path, stop, maxExpandedArchive);
    if (source.archiveIndex) {
        const auto index = *source.archiveIndex;
        return index < paths.size() && paths[index].stem() == name ? paths[index] : fs::path{};
    }
    const auto found = std::ranges::find_if(paths, [&](const fs::path& path) { return path.stem() == name; });
    return found != paths.end() ? *found : fs::path{};
}

} // namespace

namespace {

std::int64_t observationBytes(const EncReliefObservations& data) {
    auto bytes = data.datumRegions.capacity() * sizeof(ReliefDatumRegionStorage);
    for (const auto& region : data.datumRegions) bytes += region.wkb.capacity() + region.datum.id.capacity();
    return static_cast<std::int64_t>(bytes + data.controls.capacity() * sizeof(ReliefControl) +
                                     data.shorelines.capacity() * sizeof(ReliefContourSegment) +
                                     data.coverageWkb.capacity() + data.landWkb.capacity() + data.waterWkb.capacity());
}

} // namespace

struct EncReliefData::Source {
    Source() = default;
    Source(const Source&) = delete;
    Source& operator=(const Source&) = delete;
    ~Source() { relief_profile::adjust(relief_profile::Gauge::observationBytes, -bytes); }

    void hold(EncReliefObservations value) {
        if (resources) {
            auto charge = resources->tryReserve(ResourceKind::decodedFeatures, observationBytes(value));
            if (!charge) throw ResourcePressure("ENC relief observations residency");
            reservation = std::move(*charge);
        }
        relief_profile::adjust(relief_profile::Gauge::observationBytes, -bytes);
        observations = std::move(value);
        bytes = observationBytes(*observations);
        relief_profile::adjust(relief_profile::Gauge::observationBytes, bytes);
    }

    fs::path file;
    std::mutex mutex;
    std::shared_ptr<ResourceManager> resources;
    ResourceReservation reservation;
    std::optional<EncReliefObservations> observations;
    std::int64_t bytes{};
};

EncReliefData::EncReliefData(EncReliefObservations observations) : source_(std::make_shared<Source>()) {
    source_->hold(std::move(observations));
}

EncReliefData EncReliefData::stored(fs::path file) {
    EncReliefData result;
    result.source_->hold({});
    result.source_->observations.reset();
    result.source_->file = std::move(file);
    return result;
}

void EncReliefData::manageResources(std::shared_ptr<ResourceManager> resources) {
    const std::lock_guard lock(source_->mutex);
    if (source_->observations && resources && !source_->resources) {
        auto charge = resources->tryReserve(ResourceKind::decodedFeatures, source_->bytes);
        if (!charge) throw ResourcePressure("ENC relief observations residency");
        source_->reservation = std::move(*charge);
    }
    source_->resources = std::move(resources);
}

const EncReliefObservations& EncReliefData::observations() const {
    const std::lock_guard lock(source_->mutex);
    if (!source_->observations) {
        try {
            const relief_profile::Scope timer(relief_profile::Stage::encCacheRead);
            source_->hold(readObservations(source_->file, source_->resources.get()));
        } catch (const ResourcePressure&) {
            throw;
        } catch (const std::exception& error) {
            std::error_code ignored;
            fs::remove_all(source_->file.parent_path(), ignored);
            throw std::runtime_error("Stored ENC relief observations are damaged: " + std::string(error.what()));
        }
    }
    return *source_->observations;
}

std::optional<EncReliefData> prepareEncRelief(const fs::path& cacheDirectory, std::string_view cell,
    std::shared_ptr<const DatasetGeneration> generation, Bounds partition, std::stop_token stop,
    std::shared_ptr<ResourceManager> resources) {
#ifdef BBN_HAS_FEATURE_DATABASE
    if (!generation || generation->featureDatabase().empty() || !partition.valid() ||
        partition.west == partition.east || partition.south == partition.north || stop.stop_requested()) {
        return std::nullopt;
    }
    const auto& version = generation->version();
    Xxh64 selector;
    selector.add(version.source.data(), version.source.size());
    selector.add("\0", 1);
    selector.add(version.member.data(), version.member.size());
    const std::array edges{partition.west, partition.south, partition.east, partition.north};
    selector.add(edges.data(), sizeof(edges));
    const auto key = version.fingerprint + '-' + std::to_string(selector.value());
    const auto cache = cacheDirectory / "relief-enc-v12";
    const auto target = cache / key;
    const auto emptyRecord = "empty ENC relief partition v1\n" + key + '\n' + std::string(cell) + '\n';
    const auto cachedEmpty = [&] {
        const auto marker = target / "empty";
        std::error_code error;
        if (!fs::is_regular_file(fs::symlink_status(marker, error))) return false;
        try {
            if (!std::ranges::equal(readWholeFile(marker, emptyRecord.size()), emptyRecord)) return false;
        } catch (const std::runtime_error&) {
            return false;
        }
        markCacheEntryUsed(target);
        return true;
    };
    const auto open = [&]() -> std::optional<EncReliefData> {
        auto cached = probeCache(target, cell);
        if (cached) {
            cached->cacheKey = key;
            cached->name = cell;
            cached->generation = generation;
            cached->manageResources(resources);
        }
        return cached;
    };
    if (auto cached = open()) {
        relief_profile::count(relief_profile::Counter::encCacheHits);
        return cached;
    }
    if (cachedEmpty()) {
        relief_profile::count(relief_profile::Counter::encCacheHits);
        return std::nullopt;
    }
    const relief_profile::Scope timer(relief_profile::Stage::encPrepare);
    fs::create_directories(cache);
    const EncStaging temporary(cache);
    const auto bundle = temporary.path() / "ready";
    fs::create_directory(bundle);
    const auto data = readNormalizedReliefPartition(*generation, cell, partition, bundle / "depth.tif", stop, resources);
    if (!data || stop.stop_requested()) return std::nullopt;
    const auto& observations = data->observations;
    const bool empty = observations.controls.empty() && observations.shorelines.empty() &&
        observations.coverageWkb.empty() && observations.landWkb.empty() && observations.waterWkb.empty();
    ResourceReservation staging;
    if (empty) {
        const auto bytes = std::span(reinterpret_cast<const std::uint8_t*>(emptyRecord.data()), emptyRecord.size());
        publishFile(bundle / "empty", {bytes});
    } else {
        if (resources) {
            const auto bytes = observationBytes(observations);
            auto charge = resources->tryReserve(ResourceKind::preparation, (2U << 20) + bytes * 3);
            if (!charge) throw ResourcePressure("Normalized relief observation serialization");
            staging = std::move(*charge);
        }
        if (!saveObservations(bundle, observations, data->hasDepth, stop) || stop.stop_requested()) return std::nullopt;
        saveDatums(bundle, data->datums);
    }
    if (stop.stop_requested()) return std::nullopt;
    std::error_code error;
    fs::rename(bundle, target, error);
    if (error) {
        if (auto cached = open()) return cached;
        if (cachedEmpty() || stop.stop_requested()) return std::nullopt;
        fs::rename(target, temporary.path() / "damaged", error);
        if (!error) fs::rename(bundle, target, error);
        if (error) throw std::runtime_error("Cannot publish normalized ENC relief cache: " + error.message());
    }
    if (empty) return std::nullopt;
    relief_profile::count(relief_profile::Counter::encPrepared);
    return open();
#else
    static_cast<void>(cacheDirectory);
    static_cast<void>(cell);
    static_cast<void>(generation);
    static_cast<void>(partition);
    static_cast<void>(stop);
    static_cast<void>(resources);
    return std::nullopt;
#endif
}

std::optional<EncReliefData> prepareEncRelief(const fs::path& cacheDirectory, std::string_view cell,
                                              const EncSource& source, std::stop_token stop,
                                              std::shared_ptr<ResourceManager> resources) {
    if (source.path.empty() || stop.stop_requested()) return std::nullopt;
    const auto files = encSourceFiles(source);
    if (files.empty()) return std::nullopt;
    std::uintmax_t total = 0;
    for (const auto& file : files) {
        std::error_code error;
        const auto size = fs::file_size(file, error);
        if (error || size > maxSourceBytes - total || stop.stop_requested()) return std::nullopt;
        total += size;
    }

    const auto selector = std::string(cell) + "#" +
        (source.archiveIndex ? std::to_string(*source.archiveIndex) : std::string{}) + "#" +
        (source.expectedUpdate ? std::to_string(*source.expectedUpdate) : std::string{});
    const auto fingerprint = encSourcesFingerprint(files, stop, {}, cacheDirectory);
    if (!source.fingerprint.empty() && fingerprint != source.fingerprint) return std::nullopt;
    const auto cache = cacheDirectory / cacheDirectoryName;
    const auto target = cache / (fingerprint + "-" + encSourcesFingerprint({}, stop, selector));
    const auto key = target.filename().string();
    if (auto cached = probeCache(target, cell)) {
        relief_profile::count(relief_profile::Counter::encCacheHits);
        cached->cacheKey = key;
        cached->name = std::string(cell);
        cached->manageResources(std::move(resources));
        return cached;
    }
    if (stop.stop_requested()) return std::nullopt;
    ResourceReservation work;
    if (resources) {
        auto charge = resources->tryReserve(ResourceKind::preparation,
            (4U << 20) + std::min<std::uintmax_t>(total, 128ULL << 20) * 8);
        if (!charge) throw ResourcePressure("ENC relief ingestion");
        work = std::move(*charge);
    }
    const relief_profile::Scope timer(relief_profile::Stage::encPrepare);
    registerGdalDrivers();

    fs::create_directories(cache);
    const EncStaging temporary(cache);
    auto reading = std::make_optional<relief_profile::Scope>(relief_profile::Stage::encRead);
    const auto base = prepareSource(temporary.path(), cell, source, files, source.path.extension() == ".000", stop);
    if (base.empty() || stop.stop_requested()) return std::nullopt;
    auto driverSource = base;
    auto dataset = openCell(driverSource);
    const auto hasExpectedUpdate = [&] {
        if (!dataset || !source.expectedUpdate) return static_cast<bool>(dataset);
        auto* header = dataset->GetLayerByName("DSID");
        if (!header) return false;
        header->ResetReading();
        const Feature row(header->GetNextFeature(), &OGRFeature::DestroyFeature);
        const auto update = row ? number(*row, "DSID_UPDN") : std::nullopt;
        header->ResetReading();
        return update && *update == *source.expectedUpdate;
    };
    if (!hasExpectedUpdate() && source.expectedUpdate) {
        const auto driver = stageReissuedEncForDriver(base, temporary.path() / "driver", stop);
        if (!driver.empty()) {
            driverSource = driver;
            dataset = openCell(driverSource);
        }
        if (!hasExpectedUpdate()) return std::nullopt;
    }
    if (!dataset) return std::nullopt;
    EncReliefObservations observations;
    const auto info = cellInfo(*dataset, stop);
    const SoundingDatums datums(*dataset, cell, stop);
    reading.reset();
    {
        const relief_profile::Scope geometry(relief_profile::Stage::encGeometry);
        const auto coverage = collectCoverage(*dataset, info.longitude, stop, resources.get());
        observations.coverageWkb = encodePolygon(coverage, stop);
        observations.landWkb = encodePolygon(
            collectSurface(*dataset, {"LNDARE"}, info.longitude, coverage, stop, resources.get()), stop);
        // Use the charted footprint even for depth ranges that dry at chart datum.
        observations.waterWkb = encodePolygon(
            collectSurface(*dataset, {"DEPARE", "DRGARE"}, info.longitude, coverage, stop, resources.get()), stop);
    }
    {
        const relief_profile::Scope collecting(relief_profile::Stage::encObservations);
        collectObservations(*dataset, info, datums, observations, stop);
    }
    if (stop.stop_requested()) return std::nullopt;

    const auto bundle = temporary.path() / "ready";
    fs::create_directory(bundle);
    bool hasDepth = false;
    OGRSpatialReference projection;
    if (const auto step = encProjection(info, projection)) {
        const relief_profile::Scope depthGrid(relief_profile::Stage::encDepthGrid);
        std::optional<harbor::Mesh> mesh;
        try {
            mesh.emplace(harbor::buildChartedWater(driverSource, *step, stop));
        } catch (const std::runtime_error&) {
            // Some cells encode observations but no complete water areas.
            // Their exact ENC controls still complement regional relief.
        }
        if (mesh && !stop.stop_requested()) hasDepth = writeBathymetry(*mesh, projection, bundle / "depth.tif", *step, stop);
    }

    if (stop.stop_requested() ||
        (!hasDepth && observations.controls.empty() && observations.shorelines.empty() &&
         observations.coverageWkb.empty() && observations.landWkb.empty() && observations.waterWkb.empty()) ||
        encSourcesFingerprint(files, stop, {}, cacheDirectory) != fingerprint ||
        !saveObservations(bundle, observations, hasDepth, stop)) {
        return std::nullopt;
    }
    saveDatums(bundle, datums.info());
    std::error_code error;
    fs::rename(bundle, target, error);
    if (error) {
        // A concurrent preparation may have published the same snapshot.
        if (auto cached = probeCache(target, cell)) {
            cached->cacheKey = key;
            cached->name = std::string(cell);
            cached->manageResources(std::move(resources));
            return cached;
        }
        if (stop.stop_requested()) return std::nullopt;
        std::error_code repair;
        fs::rename(target, temporary.path() / "damaged", repair);
        if (!repair) fs::rename(bundle, target, repair);
        if (repair) throw std::runtime_error("Cannot publish ENC relief cache: " + repair.message());
    }
    relief_profile::count(relief_profile::Counter::encPrepared);
    EncReliefData data(std::move(observations));
    data.datums = datums.info();
    if (hasDepth) data.rasters.push_back(depthRaster(target / "depth.tif", data.datums.depthRaster, data.datums.edition, cell));
    data.cacheKey = key;
    data.name = std::string(cell);
    data.manageResources(std::move(resources));
    return data;
}

std::optional<EncReliefData> prepareEncRelief(const fs::path& cacheDirectory, std::string_view cell,
                                              std::stop_token stop, std::shared_ptr<ResourceManager> resources) {
    if (stop.stop_requested()) return std::nullopt;
    const auto id = normalizeNoaaCell(cell);
    return prepareEncRelief(cacheDirectory, id, {cacheDirectory / "noaa" / (id + ".zip"), {}, {}},
                            stop, std::move(resources));
}

} // namespace chart
