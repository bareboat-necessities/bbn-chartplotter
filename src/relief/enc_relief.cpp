/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "relief/enc_relief.hpp"
#include "relief/enc_polygon_union.hpp"
#include "relief/relief_profile.hpp"
#include "scheduler/resource_manager.hpp"
#include "terrain/terrain.hpp"
#include "util/cache_file.hpp"
#include "util/xxhash64.hpp"
#include "util/zstd_codec.hpp"

#ifdef BBN_HAS_FEATURE_DATABASE
#include "relief/enc_relief_model.hpp"
#endif

#include <gdal_priv.h>
#include <geos_c.h>
#include <ogr_api.h>
#include <ogrsf_frmts.h>

#include <algorithm>
#include <array>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <mutex>
#include <span>
#include <stdexcept>

namespace chart {
namespace {

namespace fs = std::filesystem;

using Feature = std::unique_ptr<OGRFeature, decltype(&OGRFeature::DestroyFeature)>;
using Geometry = std::unique_ptr<OGRGeometry>;

constexpr std::uint32_t maxControls = 750'000;
constexpr std::uint32_t maxContourSegments = 250'000;
constexpr std::uint32_t maxPolygonBytes = 8U << 20;
constexpr std::uint32_t maxDatumRegions = 4096;
constexpr std::uint32_t maxDatumRegionBytes = 16U << 20;
constexpr std::size_t maxDatumIdentifier = 512;
constexpr std::array cacheMagic{'E', 'N', 'C', 'R', 'E', 'L', '9', '\0'};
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
#ifdef BBN_HAS_FEATURE_DATABASE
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
    if (bool(header->hasDepth) != !datums->depthSurfaces.empty()) return std::nullopt;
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

#endif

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

} // namespace chart
