/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "downloader/openseamap_catalog.hpp"
#include "downloader/http_fetch.hpp"
#include "core/coordinates.hpp"
#include "util/cache_file.hpp"
#include "util/gdal_registration.hpp"
#include "world_coastline_data.hpp"

#include <cpl_json.h>
#include <gdal_priv.h>
#include <ogrsf_frmts.h>

#include <algorithm>
#include <array>
#include <fstream>
#include <numbers>
#include <numeric>
#include <ranges>
#include <stdexcept>

namespace chart {
namespace {

namespace fs = std::filesystem;
using Geometry = std::unique_ptr<OGRGeometry>;

constexpr const char* serviceFootprint =
#include "openseamap_coverage.inc"
;
constexpr std::string_view geofabrikPrefix = "https://download.geofabrik.de/";

void checkStop(std::stop_token stop) {
    if (stop.stop_requested()) throw std::runtime_error("OpenSeaMap source selection canceled");
}

Geometry fromWkb(std::span<const std::uint8_t> bytes) {
    OGRGeometry* shape{};
    if (bytes.empty() || OGRGeometryFactory::createFromWkb(bytes.data(), nullptr, &shape, bytes.size()) != OGRERR_NONE) {
        throw std::runtime_error("Invalid OpenSeaMap source footprint");
    }
    return Geometry(shape);
}

Bounds envelope(const OGRGeometry& shape) {
    OGREnvelope bounds;
    shape.getEnvelope(&bounds);
    return {bounds.MinX, bounds.MinY, bounds.MaxX, bounds.MaxY};
}

OGRPolygon rectangle(Bounds bounds) {
    OGRLinearRing ring;
    ring.addPoint(bounds.west, bounds.south);
    ring.addPoint(bounds.east, bounds.south);
    ring.addPoint(bounds.east, bounds.north);
    ring.addPoint(bounds.west, bounds.north);
    ring.closeRings();
    OGRPolygon shape;
    shape.addRing(&ring);
    return shape;
}

OGRPolygon radiusPolygon(Point center, double radiusNm) {
    const GeoPoint origin{center.x, center.y};
    const auto radius = radiusNm * 1852.0;
    OGRLinearRing ring;
    if (center.y > 80.0 && geodesicInverse(origin, {center.x, 90.0}).distanceMetres <= radius) {
        // A polar circle contains every meridian. Close it explicitly along
        // the map's pole boundary rather than across a longitude discontinuity.
        for (int longitude = -180; longitude <= 180; ++longitude) {
            double outside = 60.0, inside = 90.0;
            for (int step = 0; step < 28; ++step) {
                const auto latitude = std::midpoint(outside, inside);
                if (geodesicInverse(origin, {static_cast<double>(longitude), latitude}).distanceMetres <= radius) {
                    inside = latitude;
                } else {
                    outside = latitude;
                }
            }
            ring.addPoint(longitude, inside);
        }
        ring.addPoint(180.0, 90.0);
        ring.addPoint(-180.0, 90.0);
        ring.closeRings();
    } else {
        for (const auto& point : rangeRing(origin, radius, 360)) {
            ring.addPoint(center.x + std::remainder(point.longitude - center.x, 360.0), point.latitude);
        }
    }
    OGRPolygon polygon;
    polygon.addRing(&ring);
    return polygon;
}

// Spherical equal-area coordinates for the small geographic intersections
// reported to the user. Input rings have already been densified as needed.
double ringArea(const OGRLinearRing& ring) {
    constexpr auto radians = std::numbers::pi / 180.0;
    double result{};
    for (int point = 1; point < ring.getNumPoints(); ++point) {
        result += (ring.getX(point) - ring.getX(point - 1)) *
            (std::sin(ring.getY(point) * radians) + std::sin(ring.getY(point - 1) * radians));
    }
    return std::abs(result) * radians * 0.5;
}

double shapeArea(const OGRGeometry& shape) {
    if (shape.IsEmpty()) return 0.0;
    switch (wkbFlatten(shape.getGeometryType())) {
    case wkbPolygon: {
        const auto& polygon = *shape.toPolygon();
        double area = ringArea(*polygon.getExteriorRing());
        for (int i = 0; i < polygon.getNumInteriorRings(); ++i) area -= ringArea(*polygon.getInteriorRing(i));
        return std::max(area, 0.0);
    }
    case wkbMultiPolygon:
    case wkbGeometryCollection: {
        double area{};
        for (const auto* part : *shape.toGeometryCollection()) area += shapeArea(*part);
        return area;
    }
    default:
        return 0.0;
    }
}

void appendPolygons(const OGRGeometry& shape, OGRMultiPolygon& polygons) {
    switch (wkbFlatten(shape.getGeometryType())) {
    case wkbPolygon:
        polygons.addGeometry(&shape);
        break;
    case wkbMultiPolygon:
    case wkbGeometryCollection:
        for (const auto* part : *shape.toGeometryCollection()) appendPolygons(*part, polygons);
        break;
    default:
        break;
    }
}

const OGRGeometry& worldLand() {
    static const auto land = [] {
        // Use the bundled Natural Earth background as a coarse acquisition hint.
        CPLJSONDocument document;
        if (!document.LoadMemory(worldCoastlineGeoJson)) throw std::runtime_error("Cannot read world coastline hint");
        OGRMultiPolygon landPolygons;
        for (const auto& feature : document.GetRoot().GetArray("features")) {
            const auto json = feature.GetObj("geometry").Format(CPLJSONObject::PrettyFormat::Plain);
            const Geometry geometry(OGRGeometryFactory::createFromGeoJson(json.c_str()));
            if (!geometry) throw std::runtime_error("Cannot decode world coastline hint");
            const Geometry repaired(geometry->MakeValid());
            if (!repaired) throw std::runtime_error("Cannot repair world coastline hint");
            appendPolygons(*repaired, landPolygons);
        }
        Geometry result(landPolygons.UnionCascaded());
        if (!result || result->IsEmpty()) throw std::runtime_error("Empty world coastline hint");
        return result;
    }();
    return *land;
}

bool geographicId(std::string_view value) {
    return !value.empty() && value.size() <= 80 && value.find_first_not_of(
        "0123456789abcdefghijklmnopqrstuvwxyz-_") == std::string_view::npos;
}

bool isSupportedPackage(std::string_view identity, std::string_view url) {
    if (!geographicId(identity) || !url.starts_with(geofabrikPrefix) || url.find_first_not_of(
            "0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ-_.:/") != std::string_view::npos ||
        url.find("/../") != std::string_view::npos || !url.ends_with("-latest.osm.pbf")) return false;

    const auto path = url.substr(geofabrikPrefix.size());
    constexpr std::string_view australianPrefix = "australia-oceania/australia/";
    if (path.starts_with(australianPrefix)) {
        // Use the state extracts directly, as in the service footprint generator.
        constexpr std::array<std::string_view, 6> supported{
            "act", "new-south-wales", "queensland", "south-australia", "tasmania", "victoria"};
        if (std::ranges::find(supported, identity) == supported.end()) return false;
        const std::string id(identity);
        return path.substr(australianPrefix.size()) == id + "/" + id + "-latest.osm.pbf";
    }

    constexpr std::array excluded{"alps", "britain-and-ireland", "ceuta", "dach", "europe", "georgia",
                                  "great-britain", "melilla", "turkey"};
    if (std::ranges::find(excluded, identity) != excluded.end()) return false;
    if (identity == "kaliningrad") return path == "russia/kaliningrad/kaliningrad-latest.osm.pbf";
    return path.starts_with("europe/");
}

Geometry intersect(const OGRGeometry& left, const OGRGeometry& right) {
    Geometry result(left.Intersection(&right));
    if (!result) throw std::runtime_error("Cannot intersect OpenSeaMap source footprints");
    return result;
}

Geometry difference(const OGRGeometry& left, const OGRGeometry& right) {
    Geometry result(left.Difference(&right));
    if (!result) throw std::runtime_error("Cannot compare OpenSeaMap source footprints");
    return result;
}

void writeSidecar(const fs::path& source, std::string_view suffix, std::span<const std::uint8_t> bytes) {
    auto path = source;
    path += suffix;
    publishFile(path, {bytes});
}

} // namespace

const OGRGeometry& openseamapCoverageGeometry() {
    static const auto footprint = [] {
        Geometry result(OGRGeometryFactory::createFromGeoJson(serviceFootprint));
        if (!result || !result->IsValid()) throw std::runtime_error("Cannot open the OpenSeaMap service footprint");
        return result;
    }();
    return *footprint;
}

bool openseamapCoverageIntersects(Bounds bounds) {
    if (!bounds.valid() || bounds.west == bounds.east || bounds.south == bounds.north) return false;
    const auto& service = openseamapCoverageGeometry();
    if (!envelope(service).intersects(bounds)) return false;
    const auto shape = rectangle(bounds);
    return service.Intersects(&shape);
}

bool openseamapRadiusOverlapsCoverage(Point center, double radiusNm) {
    const auto requested = radiusPolygon(center, radiusNm);
    const auto& service = openseamapCoverageGeometry();
    return envelope(service).intersects(envelope(requested)) && service.Intersects(&requested);
}

bool openseamapFootprintMayContainMarineWater(const OGRGeometry& footprint) {
    if (!worldLand().Contains(&footprint)) return true;
    static const Geometry coastline(worldLand().Boundary());
    if (!coastline) throw std::runtime_error("Cannot derive marine source hint");
    // Allow for the generalization in the bundled 1:110m coastline. A true
    // harbor can lie just inside the coarse land outline.
    constexpr double coastMarginDegrees = 0.12;
    const auto latitude = envelope(footprint).center().y;
    const auto eastWestScale = std::max(0.1, std::cos(latitude * std::numbers::pi / 180.0));
    const auto distance = coastline->Distance(&footprint);
    return distance < coastMarginDegrees / eastWestScale;
}

std::vector<ProviderCell> readOpenSeaMapCatalogue(const fs::path& file, std::stop_token stop) {
    if (fs::file_size(file) > openSeaMapCatalogueBytes) throw std::runtime_error("OpenSeaMap catalogue exceeds its limit");
    CPLJSONDocument document;
    if (!document.Load(file.string())) throw std::runtime_error("Cannot read the Geofabrik GeoJSON index");
    const auto features = document.GetRoot().GetArray("features");
    if (features.Size() <= 0 || features.Size() > 2000) throw std::runtime_error("Invalid Geofabrik extract count");
    std::vector<ProviderCell> result;
    const auto& service = openseamapCoverageGeometry();
    for (const auto& feature : features) {
        checkStop(stop);
        const auto properties = feature.GetObj("properties");
        const auto identity = properties.GetString("id");
        const auto url = properties.GetObj("urls").GetString("pbf");
        if (!isSupportedPackage(identity, url)) continue;
        const auto json = feature.GetObj("geometry").Format(CPLJSONObject::PrettyFormat::Plain);
        Geometry footprint(OGRGeometryFactory::createFromGeoJson(json.c_str()));
        if (!footprint || footprint->IsEmpty()) throw std::runtime_error("Invalid Geofabrik footprint for " + identity);
        if (!footprint->IsValid()) footprint.reset(footprint->MakeValid());
        if (!footprint) throw std::runtime_error("Cannot repair Geofabrik footprint for " + identity);
        auto supported = intersect(*footprint, service);
        if (shapeArea(*supported) <= 0) continue;
        ProviderCell cell;
        cell.provider = ChartProvider::openseamap;
        cell.cell = cell.packageId = "geofabrik-" + identity;
        cell.title = properties.GetString("name");
        cell.producer = openSeaMapProducer;
        cell.packageUrl = cell.packageVersion = url;
        cell.coverage.push_back(envelope(*supported));
        cell.sourceCoverage.resize(supported->WkbSize());
        if (supported->exportToWkb(wkbNDR, cell.sourceCoverage.data()) != OGRERR_NONE) {
            throw std::runtime_error("Cannot serialize the Geofabrik footprint for " + identity);
        }
        result.push_back(std::move(cell));
    }
    return result;
}

OpenSeaMapRadiusSelection selectOpenSeaMapRadius(Point center, double radiusNm, const ProviderCatalogue& catalogue,
                                                const fs::path& cache, std::stop_token stop) {
    OpenSeaMapRadiusSelection selection;
    const auto requested = radiusPolygon(center, radiusNm);
    const auto& service = openseamapCoverageGeometry();
    if (!envelope(service).intersects(envelope(requested))) return selection;
    auto supported = intersect(requested, service);
    const auto requestedArea = shapeArea(requested);
    const auto supportedArea = shapeArea(*supported);
    if (supportedArea <= 0) return selection;
    selection.supportedFraction = std::clamp(supportedArea / requestedArea, 0.0, 1.0);
    const auto bounds = envelope(requested);
    struct Candidate {
        const ProviderCell* cell;
        Geometry part;
        double footprintArea;
        bool cached;
    };
    std::vector<Candidate> candidates;
    for (const auto& [id, cell] : catalogue) {
        checkStop(stop);
        if (cell.provider != ChartProvider::openseamap || cell.sourceCoverage.empty() || cell.installedOnly() ||
            cell.coverage.empty() || !cell.coverage.front().intersects(bounds)) continue;
        const auto footprint = fromWkb(cell.sourceCoverage);
        auto part = intersect(*footprint, *supported);
        if (shapeArea(*part) > 0) {
            candidates.push_back({&cell, std::move(part), shapeArea(*footprint),
                                  fs::is_regular_file(providerPackagePath(cache, cell))});
        }
    }
    std::ranges::sort(candidates, [](const Candidate& lhs, const Candidate& rhs) {
        // Reuse sources already on disk, then start with the smallest footprints.
        return std::tuple{!lhs.cached, lhs.footprintArea, lhs.cell->cell} <
               std::tuple{!rhs.cached, rhs.footprintArea, rhs.cell->cell};
    });
    std::vector<const Candidate*> chosen;
    auto uncovered = std::move(supported);
    constexpr double negligibleFraction = 1e-9;
    const auto minimumArea = negligibleFraction * requestedArea;
    for (const auto& candidate : candidates) {
        checkStop(stop);
        auto residual = difference(*uncovered, *candidate.part);
        if (shapeArea(*uncovered) - shapeArea(*residual) <= minimumArea) continue;
        // A parent needed to cover a remaining gap obsoletes child downloads it covers.
        std::erase_if(chosen, [&](const Candidate* previous) {
            return shapeArea(*difference(*previous->part, *candidate.part)) <= minimumArea;
        });
        chosen.push_back(&candidate);
        uncovered = std::move(residual);
        if (shapeArea(*uncovered) <= minimumArea) break;
    }
    selection.sourceFraction = std::clamp((supportedArea - shapeArea(*uncovered)) / requestedArea, 0.0, 1.0);
    for (const auto* candidate : chosen) {
        selection.ids.push_back(candidate->cell->id());
        selection.marineWater |= openseamapFootprintMayContainMarineWater(*candidate->part);
    }
    return selection;
}

fs::path openseamapMarineWaterPath(const fs::path& cache) {
    return cache / "providers" / "openseamap" / "packages" / (std::string(openSeaMapMarineWaterPackage) + ".zip");
}

void validateOpenSeaMapPbf(const fs::path& file, std::stop_token stop) {
    checkStop(stop);
    std::ifstream stream(file, std::ios::binary);
    std::array<unsigned char, 4> prefix{};
    stream.read(reinterpret_cast<char*>(prefix.data()), prefix.size());
    std::size_t length{};
    for (auto byte : prefix) length = (length << 8) | byte;
    if (!stream || length < 11 || length > 64 * 1024) throw std::runtime_error("Invalid OSM PBF block header");
    std::string header(length, '\0');
    stream.read(header.data(), header.size());
    if (!stream || header.find(std::string_view("\x0a\x09OSMHeader", 11)) == header.npos) {
        throw std::runtime_error("Invalid OSM PBF header block");
    }
}

void validateOpenSeaMapMarineWater(const fs::path& file, std::stop_token stop) {
    checkStop(stop);
    registerGdalDrivers();
    const auto path = "/vsizip/{" + file.string() + "}/water-polygons-split-4326/water_polygons.shp";
    const auto handle = GDALOpenEx(path.c_str(), GDAL_OF_VECTOR | GDAL_OF_READONLY, nullptr, nullptr, nullptr);
    if (!handle) throw std::runtime_error("Expected ocean polygons in the OpenSeaMap marine geometry package");
    GDALClose(handle);
}

void writeOpenSeaMapPackageMetadata(const fs::path& source, const ProviderCell& cell) {
    if (!cell.sourceCoverage.empty()) writeSidecar(source, ".coverage.wkb", cell.sourceCoverage);
    if (!cell.packageUrl.empty()) writeSidecar(source, ".source-url", {
        reinterpret_cast<const std::uint8_t*>(cell.packageUrl.data()), cell.packageUrl.size()});
    const auto lastModified = readHttpValidator(httpValidatorFile(source)).lastModified;
    writeSidecar(source, ".source-version", {
        reinterpret_cast<const std::uint8_t*>(lastModified.data()), lastModified.size()});
}

} // namespace chart
