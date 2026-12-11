/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "relief/enc_relief_model.hpp"
#include "relief/enc_polygon_union.hpp"

#include "charts/spatial_metadata.hpp"
#include "charts/spatial_partition.hpp"
#include "enc/chart_observations.hpp"
#include "relief/enc_relief_constraints.hpp"
#include "relief/relief_profile.hpp"
#include "scheduler/resource_manager.hpp"
#include "terrain/enc_land_sources.hpp"
#include "terrain/terrain.hpp"

#include <ogrsf_frmts.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <map>
#include <stdexcept>

namespace chart {
namespace {

using Geometry = std::unique_ptr<OGRGeometry>;
constexpr std::size_t maxControls = 128'000;
constexpr std::size_t maxShorelines = 128'000;
constexpr std::size_t maxPolygonBytes = 8U << 20;
constexpr std::size_t maxDatums = 64;
constexpr std::size_t maxPartitionBytes = 32U << 20;

constexpr std::string_view reliefClasses[]{
    "M_COVR", "DataCoverage", "NoDataArea", "UNSARE", "UnsurveyedArea", "LNDARE", "LandArea",
    "COALNE", "Coastline", "SLCONS", "ShorelineConstruction", "LNDELV", "LandElevation",
    "SLOTOP", "SlopeTopline", "VEGATN", "Vegetation", "DEPARE", "DepthArea", "DRGARE", "DredgedArea",
    "DryingArea", "WaterArea", "SOUNDG", "Sounding",
    "UWTROC", "UnderwaterAwashRock", "WRECKS", "Wreck", "OBSTRN", "Obstruction",
};
constexpr std::string_view contourClasses[]{
    "DEPCNT", "DepthContour", "ElevationContour", "LNDELV", "LandElevation", "COALNE", "Coastline",
    "SLOTOP", "SlopeTopline", "VEGATN", "Vegetation",
};

Geometry decode(std::span<const std::uint8_t> wkb) {
    OGRGeometry* raw{};
    if (wkb.empty() || OGRGeometryFactory::createFromWkb(wkb.data(), nullptr, &raw, wkb.size(), wkbVariantIso) != OGRERR_NONE) {
        return {};
    }
    return Geometry(raw);
}

std::vector<std::uint8_t> encode(const Geometry& shape) {
    if (!shape || shape->IsEmpty()) return {};
    const auto bytes = shape->WkbSize();
    if (bytes > maxPolygonBytes) throw std::runtime_error("Normalized relief polygon exceeds the partition limit");
    std::vector<std::uint8_t> wkb(bytes);
    if (shape->exportToWkb(wkbNDR, wkb.data(), wkbVariantIso) != OGRERR_NONE) {
        throw std::runtime_error("Cannot encode normalized relief polygon");
    }
    return wkb;
}

template <class Callback>
void geometryParts(const OGRGeometry& geometry, const Callback& callback, std::stop_token stop) {
    if (stop.stop_requested() || geometry.IsEmpty()) return;
    switch (wkbFlatten(geometry.getGeometryType())) {
    case wkbMultiPoint:
    case wkbMultiLineString:
    case wkbMultiPolygon:
    case wkbGeometryCollection:
        for (const auto* part : *geometry.toGeometryCollection()) geometryParts(*part, callback, stop);
        return;
    default:
        callback(geometry);
    }
}

class PartitionMemory {
public:
    explicit PartitionMemory(const std::shared_ptr<ResourceManager>& resources) {
        if (!resources) return;
        auto admitted = resources->tryReserve(ResourceKind::preparation, 512U << 10);
        if (!admitted) throw ResourcePressure("Normalized relief partition working memory");
        charge_ = std::move(*admitted);
    }

    void add(std::size_t bytes) {
        if (bytes > maxPartitionBytes - used_) {
            throw std::runtime_error("Normalized relief partition exceeded its geometry or observation limit");
        }
        used_ += bytes;
        const auto admitted = (used_ + stride - 1) / stride * stride;
        if (admitted > charge_.bytes() && !charge_.tryGrow(admitted - charge_.bytes())) {
            throw ResourcePressure("Normalized relief partition working memory");
        }
    }

private:
    static constexpr std::size_t stride = 128U << 10;
    ResourceReservation charge_;
    std::size_t used_{};
};

Bounds geographicPartition(Bounds projected) {
    const auto longitude = [](double x) { return x / metersPerDegree; };
    const auto latitude = [](double y) { return toGeographic({0.0, y}).latitude; };
    return {longitude(projected.west), latitude(projected.south), longitude(projected.east), latitude(projected.north)};
}

FeatureQueryExtent queryExtent(Bounds geographic) {
    if (geographic.east - geographic.west >= 360.0) return {-180, geographic.south, 180, geographic.north};
    return {std::remainder(geographic.west, 360.0), geographic.south,
            std::remainder(geographic.east, 360.0), geographic.north};
}

OGRPolygon rectangle(Bounds bounds) {
    OGRLinearRing ring;
    for (const auto p : {Point{bounds.west, bounds.south}, Point{bounds.east, bounds.south},
                         Point{bounds.east, bounds.north}, Point{bounds.west, bounds.north}}) {
        ring.addPoint(p.x, p.y);
    }
    ring.closeRings();
    OGRPolygon polygon;
    polygon.addRing(&ring);
    return polygon;
}

void appendPolygon(OGRMultiPolygon& output, const OGRGeometry& geometry, std::stop_token stop) {
    geometryParts(geometry, [&](const OGRGeometry& part) {
        if (wkbFlatten(part.getGeometryType()) == wkbPolygon) output.addGeometry(&part);
    }, stop);
}

Geometry merge(const OGRMultiPolygon& shapes, std::stop_token stop, const ResourceManager* resources) {
    if (shapes.IsEmpty()) return {};
    if (shapes.getNumGeometries() == 1) return Geometry(shapes.getGeometryRef(0)->clone());
    if (auto joined = tryUnionEncReliefCoverage(shapes, stop, resources)) return joined;
    if (stop.stop_requested()) return {};
    Geometry joined(shapes.UnionCascaded());
    if (!joined) throw std::runtime_error("Cannot join normalized relief polygons");
    return joined;
}

Geometry intersection(Geometry geometry, const OGRGeometry* clip) {
    if (!geometry || !clip) return geometry;
    return Geometry(geometry->Intersection(clip));
}

std::optional<double> observedNumber(const ChartFeature& feature, std::initializer_list<std::string_view> codes) {
    return chartNumber(chartAttribute(feature, codes));
}

const AttributeValue* observedQuality(const ChartFeature& feature) {
    const auto* attribute = chartAttribute(feature, {"QUASOU", "qualityOfVerticalMeasurement"});
    return attribute ? &attribute->value : nullptr;
}

bool naturalHeight(const ChartFeature& feature) {
    if (feature.sourceType == "LNDELV" && std::ranges::any_of(feature.links, [](const FeatureLink& link) {
            return link.kind == RecordKind::feature && (link.targetLayer == "WRECKS" || link.targetLayer == "Wreck");
        })) return false;
    if (harbor::isNaturalLandElevation(feature.sourceType, observedNumber(feature, {"CATSLO", "categoryOfSlope"}))) {
        return true;
    }
    if (feature.type == "SlopeTopline") {
        return harbor::isNaturalLandElevation("SLOTOP", observedNumber(feature, {"categoryOfSlope"}));
    }
    return chartFeatureType(feature, {"LandElevation", "ElevationContour", "Coastline", "Vegetation"});
}

struct DatumValue {
    VerticalDatum datum;
    std::string units;
};

// S-101 DCEG verticalDatum enumerants 1–30 use the S-57 definitions.
// A local or unrecognized value retains the identity of its record and
// cannot be interpreted as a universally transformable reference.
VerticalDatum verticalReference(const AttributeValue* attribute, std::string_view source) {
    if (!attribute) return VerticalDatum::unknown(source);
    const auto code = attributeText(*attribute);
    if (code == "MLLW" || code == "mean lower low water") return VerticalDatum::mllw();
    if (code == "MLW" || code == "mean low water") return VerticalDatum::mlw();
    if (code == "MSL" || code == "mean sea level") return VerticalDatum::msl();
    if (code == "LAT" || code == "lowest astronomical tide") return VerticalDatum::lat();
    if (code == "NAVD88" || code == "NAVD 88") return VerticalDatum::navd88();
    if (code == "EGM2008") return VerticalDatum::egm2008();
    if (code == "EGM96") return VerticalDatum::egm96();
    const auto numeric = std::string_view(code).starts_with("S57:") ? std::string_view(code).substr(4) : code;
    long value{};
    const auto parsed = std::from_chars(numeric.data(), numeric.data() + numeric.size(), value);
    if (parsed.ec == std::errc{} && parsed.ptr == numeric.data() + numeric.size()) {
        return VerticalDatum::s57(value, source);
    }
    return VerticalDatum::unknown(source);
}

class ReliefPartitionBuilder {
public:
    ReliefPartitionBuilder(NormalizedReliefPartition& result, Bounds geographic, const StoredDatasetMetadata& dataset,
        const SpatialMetadataResolver& metadata, std::shared_ptr<ResourceManager> resources, std::stop_token stop)
        : result_(result), dataset_(dataset), metadata_(metadata), geographic_(geographic), clip_(rectangle(geographic)),
          longitude_(geographic.center().x), scope_(dataset.metadata.cell + "#" + dataset.version.fingerprint),
          spacing_(std::max(8.0, (geographic.east - geographic.west) * metersPerDegree / 400.0)),
          memory_(resources), resources_(std::move(resources)), stop_(stop) {
        auto effective = metadata_.at({longitude_, geographic.center().y});
        if (effective.resourcePressure) throw ResourcePressure("Normalized relief metadata lookup");
        if (const auto* field = effective.find(MetadataCategory::soundingDatum); field && field->ambiguous) {
            result_.datums.soundings.push_back(VerticalDatum::unknown(scope_ + "#unresolved"));
        } else {
            result_.datums.soundings.push_back(datum(effective, MetadataCategory::soundingDatum));
        }
        result_.datums.depthRaster = VerticalDatum::unknown(scope_ + "#no-common-depth-surface");
        result_.datums.edition = dataset_.metadata.edition + "." + dataset_.metadata.update;
        for (const auto& region : metadata_.regions()) {
            if (chartFeatureType(region.record, {"M_SDAT", "SoundingDatum"})) ++result_.datums.areas;
        }
    }

    void record(std::size_t ordinal, const ChartFeature& feature) {
        auto raw = decode(feature.geometry);
        if (!raw || stop_.stop_requested()) return;
        auto unwrapped = unwrapSpatialGeometry(*raw, longitude_);
        if (!unwrapped) return;

        if (chartFeatureType(feature, {"SOUNDG", "Sounding"})) {
            soundings(*unwrapped, feature, ordinal);
            return;
        }
        const bool hazard = chartFeatureType(feature, {"UWTROC", "UnderwaterAwashRock", "WRECKS", "Wreck", "OBSTRN", "Obstruction"});
        if (hazard) {
            // An area or line can encode a least depth without identifying
            // its location. Never turn an arbitrary point on it into a survey.
            const auto depth = observedNumber(feature, {"VALSOU", "valueOfSounding"});
            if (chartedHazardDepthKind(depth, observedQuality(feature)) == ChartedHazardDepth::leastDepth &&
                observedNumber(feature, {"CONDTN", "condition"}) != 5.0 &&
                observedNumber(feature, {"WATLEV", "waterLevelEffect"}) != 2.0 &&
                observedNumber(feature, {"BURDEP", "buriedDepth"}).value_or(0) <= 0) {
                points(*unwrapped, feature, ordinal, ReliefControlKind::depthLimit, depth);
            }
            return;
        }

        if (chartFeatureType(feature, {"COALNE", "Coastline", "SLCONS", "ShorelineConstruction"})) {
            const auto level = observedNumber(feature, {"WATLEV", "waterLevelEffect"});
            if (level != 3 && level != 4 && level != 5 && level != 7) shoreline(*unwrapped);
        }
        const auto dimension = unwrapped->getDimension();
        if ((dimension == 0 || wkbFlatten(unwrapped->getGeometryType()) == wkbGeometryCollection) && naturalHeight(feature)) {
            if (const auto height = observedNumber(feature, {"ELEVAT", "elevation"})) {
                const auto applicable = clipped(*unwrapped);
                if (applicable) measured(*applicable, feature, ordinal, ReliefControlKind::landElevation, *height, true);
            }
        }
        if (dimension != 2) return;
        auto applicable = clipped(*unwrapped);
        if (!applicable || applicable->IsEmpty() || applicable->getDimension() != 2) return;
        if (chartFeatureType(feature, {"M_COVR", "DataCoverage", "NoDataArea"})) {
            const auto category = observedNumber(feature, {"CATCOV", "categoryOfCoverage"});
            if (chartFeatureType(feature, {"NoDataArea"}) || category == 2) polygon(*applicable, excluded_);
            else if (category == 1 || (feature.sourceType != "M_COVR" && !category)) polygon(*applicable, coverage_);
        } else if (chartFeatureType(feature, {"LNDARE", "LandArea"})) {
            polygon(*applicable, land_);
        } else if (chartFeatureType(feature, {"UNSARE", "UnsurveyedArea"})) {
            polygon(*applicable, unsurveyed_);
        } else if (chartFeatureType(feature, {"DEPARE", "DepthArea", "DRGARE", "DredgedArea", "DryingArea"})) {
            polygon(*applicable, water_);
            depthArea(*applicable, feature);
        } else if (chartFeatureType(feature, {"WaterArea"})) {
            polygon(*applicable, water_);
        }
    }

    void contour(std::size_t ordinal, const ChartFeature& feature) {
        const bool depth = chartFeatureType(feature, {"DEPCNT", "DepthContour"});
        if (!depth && !naturalHeight(feature)) return;
        const auto value = depth ? observedNumber(feature, {"VALDCO", "valueOfDepthContour"})
                                 : observedNumber(feature, {"ELEVAT", "elevation"});
        if (!value || stop_.stop_requested()) return;
        const auto raw = decode(feature.geometry);
        if (!raw || raw->getDimension() == 0) return;
        const auto unwrapped = unwrapSpatialGeometry(*raw, longitude_);
        const auto applicable = unwrapped ? clipped(*unwrapped) : nullptr;
        if (applicable && !applicable->IsEmpty()) {
            measured(*applicable, feature, ordinal,
                     depth ? ReliefControlKind::depth : ReliefControlKind::landElevation, *value, false);
        }
    }

    void finish(const std::filesystem::path& raster) {
        auto cover = merge(coverage_, stop_, resources_.get());
        const auto excluded = merge(excluded_, stop_, resources_.get());
        if (cover && excluded) cover.reset(cover->Difference(excluded.get()));
        const auto land = intersection(merge(land_, stop_, resources_.get()), cover.get());
        const auto water = intersection(merge(water_, stop_, resources_.get()), cover.get());
        const auto unsurveyed = merge(unsurveyed_, stop_, resources_.get());
        auto& observations = result_.observations;
        observations.coverageWkb = encode(cover);
        observations.landWkb = encode(land);
        observations.waterWkb = encode(water);

        // If coverage has unambiguously been excluded, return no conclusions
        // for this part. Keep incomplete records bounded to actual geometry.
        if ((cover && cover->IsEmpty()) || (!cover && excluded)) {
            observations = {};
            return;
        }
        filterCoverage(cover.get(), observations);
        if (const auto* domain = water && !water->IsEmpty() ? water.get() : cover.get(); domain &&
            (result_.datums.areas || mixedWater_ || (waterDatum_ && !waterDatum_->known()))) {
            prepareDatumRegions(*domain);
        }
        if (!stop_.stop_requested() && !depthAreas_.empty()) prepareDepthRasters(raster, unsurveyed);
        if (waterDatum_ && waterDatum_->known() && (!mixedWater_ || !result_.datums.soundings.front().known())) {
            // The tile center can be outside this cell or over a no-data hole.
            // Prefer the datum of its actual observations when they agree.
            const auto preferred = index(*waterDatum_);
            if (preferred != 0) {
                std::swap(result_.datums.soundings.front(), result_.datums.soundings[preferred]);
                for (auto& control : observations.controls) {
                    if (control.datum == 0) control.datum = preferred;
                    else if (control.datum == preferred) control.datum = 0;
                }
            }
        }
    }

private:
    void prepareDepthRasters(const std::filesystem::path& raster, const Geometry& unsurveyed) {
        const auto& observations = result_.observations;

        // Do the point grouping once, outside the per-datum raster preparation.
        std::vector<std::vector<harbor::ChartedWaterSample>> samples(result_.datums.soundings.size());
        memory_.add(observations.controls.size() * sizeof(harbor::ChartedWaterSample) * 2 +
                    samples.size() * sizeof(samples.front()));
        for (const auto& control : observations.controls) {
            if (control.kind != ReliefControlKind::depth || !depthAreas_.contains(control.datum)) continue;
            samples[control.datum].push_back({control.position.x, control.position.y, -control.elevation, true});
        }
        const auto resourceBytes = 6U << 20;
        ResourceReservation working;
        if (resources_) {
            auto admit = resources_->tryReserve(ResourceKind::elevation, resourceBytes);
            if (!admit) throw ResourcePressure("Normalized ENC charted-water grid");
            working = std::move(*admit);
        }
        const relief_profile::Scope timer(relief_profile::Stage::encDepthGrid);
        const auto requested = std::clamp(dataset_.metadata.compilationScale * 0.00028, harbor::minGridMeters, 8.0);
        const auto notSurveyed = encode(unsurveyed);
        auto& datums = result_.datums;
        for (const auto& [index, areas] : depthAreas_) {
            if (stop_.stop_requested()) return;
            auto footprintBytes = observations.coverageWkb.size() + observations.landWkb.size() + notSurveyed.size();
            for (const auto& area : areas) footprintBytes += area.geometry.size();
            if (!working.tryGrow(footprintBytes * 8)) throw ResourcePressure("Exact charted-water raster coverage");
            const auto path = raster.parent_path() / ("depth-" + std::to_string(datums.depthSurfaces.size()) + ".tif");
            if (harbor::writeChartedWaterRaster(path, requested, observations.coverageWkb, observations.landWkb,
                                              notSurveyed, areas, samples[index], stop_)) {
                datums.depthSurfaces.push_back(datums.soundings.at(index));
            }
            working.shrink(resourceBytes);
        }
        result_.hasDepth = !datums.depthSurfaces.empty();
        if (!mixedWater_ && waterDatum_ && result_.hasDepth) datums.depthRaster = *waterDatum_;
    }

    Point project(double longitude, double latitude) const {
        return mercator(longitude_ + std::remainder(longitude - longitude_, 360.0), latitude);
    }

    Geometry clipped(const OGRGeometry& shape) const {
        Geometry repaired;
        if (shape.getDimension() == 2 && !shape.IsValid()) repaired.reset(shape.MakeValid());
        const auto* geometry = repaired ? repaired.get() : &shape;
        OGREnvelope extent;
        geometry->getEnvelope(&extent);
        if (geographic_.contains({extent.MinX, extent.MinY, extent.MaxX, extent.MaxY})) {
            return Geometry(geometry->clone());
        }
        return Geometry(geometry->Intersection(&clip_));
    }

    void polygon(const OGRGeometry& geometry, OGRMultiPolygon& target) {
        geometryParts(geometry, [&](const OGRGeometry& part) {
            if (wkbFlatten(part.getGeometryType()) != wkbPolygon) return;
            memory_.add(part.WkbSize() * 5);
            OGRPolygon projected;
            const auto& original = *part.toPolygon();
            const auto ring = [&](const OGRLinearRing* source) {
                if (!source) return false;
                auto path = std::make_unique<OGRLinearRing>();
                std::optional<Point> previous;
                for (int i = 0; i < source->getNumPoints() && !stop_.stop_requested(); ++i) {
                    const auto p = project(source->getX(i), source->getY(i));
                    if (previous == p) continue;
                    path->addPoint(p.x, p.y);
                    previous = p;
                }
                path->closeRings();
                if (stop_.stop_requested() || path->getNumPoints() < 4 || path->get_Area() == 0.0) return false;
                return projected.addRingDirectly(path.release()) == OGRERR_NONE;
            };
            if (!ring(original.getExteriorRing())) return;
            for (int i = 0; i < original.getNumInteriorRings(); ++i) ring(original.getInteriorRing(i));
            if (!projected.IsEmpty() && !stop_.stop_requested()) {
                if (projected.IsValid()) target.addGeometry(&projected);
                else if (const Geometry valid{projected.MakeValid()}; valid) appendPolygon(target, *valid, stop_);
            }
        }, stop_);
    }

    void shoreline(const OGRGeometry& geometry) {
        if (geometry.getDimension() == 2) {
            const Geometry boundary(geometry.Boundary());
            if (boundary) shoreline(*boundary);
            return;
        }
        const auto section = clipped(geometry);
        if (!section) return;
        geometryParts(*section, [&](const OGRGeometry& part) {
            if (wkbFlatten(part.getGeometryType()) != wkbLineString) return;
            const auto& line = *part.toLineString();
            for (int i = 1; i < line.getNumPoints() && !stop_.stop_requested(); ++i) {
                const auto a = project(line.getX(i - 1), line.getY(i - 1));
                const auto b = project(line.getX(i), line.getY(i));
                if (a == b) continue;
                if (result_.observations.shorelines.size() == maxShorelines) {
                    throw std::runtime_error("Normalized relief partition exceeded its shoreline limit");
                }
                memory_.add(sizeof(ReliefContourSegment) * 2);
                result_.observations.shorelines.push_back({a, b, 0.0F});
            }
        }, stop_);
    }

    VerticalDatum datum(const SpatialMetadata& meta, MetadataCategory category) const {
        const auto* field = meta.find(category);
        const auto* value = field ? field->value() : nullptr;
        if (auto reference = verticalReference(value, {}); reference.known()) return reference;
        auto identity = scope_;
        identity += category == MetadataCategory::elevationDatum ? "#height" : "#depth";
        if (field) {
            for (const auto& info : field->observations) {
                if (info.ordinal) identity += '#' + std::to_string(*info.ordinal);
                else if (info.record) identity += '#' + info.record->sourceId;
            }
        }
        return VerticalDatum::unknown(identity);
    }

    DatumValue physicalMetadata(const SpatialMetadata& metadata, ReliefControlKind kind) const {
        const bool land = kind == ReliefControlKind::landElevation;
        const auto category = land ? MetadataCategory::elevationDatum : MetadataCategory::soundingDatum;
        const auto* units = metadata.value(land ? MetadataCategory::elevationUnits : MetadataCategory::depthUnits);
        return {datum(metadata, category), units ? attributeText(*units) : std::string{}};
    }

    void observeDepthDatum(const VerticalDatum& reference) {
        if (!waterDatum_) waterDatum_ = reference;
        else mixedWater_ |= *waterDatum_ != reference;
    }

    std::uint16_t index(const VerticalDatum& reference) {
        auto& table = result_.datums.soundings;
        const auto existing = std::ranges::find(table, reference);
        if (existing != table.end()) return static_cast<std::uint16_t>(existing - table.begin());
        if (table.size() == maxDatums) throw std::runtime_error("Normalized relief partition exceeded its datum limit");
        table.push_back(reference);
        return static_cast<std::uint16_t>(table.size() - 1);
    }

    void add(Point position, double height, ReliefControlKind kind, std::uint16_t datumIndex, std::size_t ordinal) {
        if (!std::isfinite(height) || std::abs(height) > 12'000) return;
        auto& controls = result_.observations.controls;
        if (controls.size() == maxControls) throw std::runtime_error("Normalized relief partition exceeded its control limit");
        memory_.add(sizeof(ReliefControl) * 2);
        const auto source = static_cast<std::uint32_t>(
            std::min(ordinal, std::size_t{std::numeric_limits<std::uint32_t>::max()}));
        controls.push_back({position, static_cast<float>(height), kind, datumIndex, source});
    }

    void soundings(const OGRGeometry& geometry, const ChartFeature& feature, std::size_t ordinal) {
        if (encodedObservationCode(observedQuality(feature), [](auto code) { return code == 2 || code == 5; })) return;
        points(geometry, feature, ordinal, ReliefControlKind::depth, {});
    }

    void points(const OGRGeometry& geometry, const ChartFeature& feature, std::size_t ordinal,
                ReliefControlKind kind, std::optional<double> depth) {
        geometryParts(geometry, [&](const OGRGeometry& part) {
            if (wkbFlatten(part.getGeometryType()) != wkbPoint) return;
            const auto& point = *part.toPoint();
            if (point.getX() < geographic_.west || point.getX() > geographic_.east ||
                point.getY() < geographic_.south || point.getY() > geographic_.north) return;
            if (!depth && !point.Is3D()) return;
            const auto encoded = depth.value_or(point.getZ());
            const MetadataQuery query{.feature = &feature, .depth = encoded,
                .soundingCoordinate = dataset_.metadata.standard == EncStandard::s101 && !depth};
            const GeoPoint position{point.getX(), point.getY()};
            const auto local = metadata_.soundingAt(position, query);
            if (!local.units) {
                if (metadata_.at(position, query).resourcePressure) throw ResourcePressure("Normalized relief metadata lookup");
                return;
            }
            const auto metres = chartMetres(encoded, attributeText(*local.units));
            if (!metres) return;
            auto reference = verticalReference(local.datum ? &*local.datum : nullptr, {});
            if (!reference.known()) {
                // Resolve record-level provenance only for unknown/uncommon datums.
                const auto full = metadata_.at(position, query);
                if (full.resourcePressure) throw ResourcePressure("Normalized relief metadata lookup");
                reference = datum(full, MetadataCategory::soundingDatum);
                if (query.soundingCoordinate && !local.datum) {
                    reference = VerticalDatum::unknown(scope_ + "#unresolved-crs:" + std::to_string(ordinal));
                }
            }
            observeDepthDatum(reference);
            add(project(point.getX(), point.getY()), -*metres, kind, index(reference), ordinal);
        }, stop_);
    }

    void measured(const OGRGeometry& geometry, const ChartFeature& feature, std::size_t ordinal,
                  ReliefControlKind kind, double value, bool discrete) {
        const MetadataQuery query{.feature = &feature, .depth = kind == ReliefControlKind::depth
            ? std::optional{value} : std::nullopt};
        if (!metadata_.visitGeometry(geometry, [&](const OGRGeometry& piece, const SpatialMetadata& metadata) {
                const auto resolved = physicalMetadata(metadata, kind);
                const auto metres = chartMetres(value, resolved.units);
                if (!metres) return;
                if (kind == ReliefControlKind::depth) observeDepthDatum(resolved.datum);
                const auto datumIndex = index(resolved.datum);
                const auto height = kind == ReliefControlKind::landElevation ? *metres : -*metres;
                geometryParts(piece, [&](const OGRGeometry& part) {
                    if (discrete && wkbFlatten(part.getGeometryType()) == wkbPoint) {
                        const auto& point = *part.toPoint();
                        add(project(point.getX(), point.getY()), height, kind, datumIndex, ordinal);
                    }
                    if (discrete) return;
                    // One extra slot makes hitting the control budget an
                    // explicit deferral rather than silently dropping the end.
                    const auto available = maxControls - result_.observations.controls.size();
                    visitSegmentedContour(part, longitude_, spacing_, available + 1, [&](Point point) {
                        add(point, height, kind, datumIndex, ordinal);
                    }, stop_);
                }, stop_);
            }, query, stop_)) mixedWater_ = true;
    }

    void depthArea(const OGRGeometry& geometry, const ChartFeature& feature) {
        const auto lower = observedNumber(feature, {"DRVAL1", "depthRangeMinimumValue"});
        const auto upper = observedNumber(feature, {"DRVAL2", "depthRangeMaximumValue"});
        if (!metadata_.visitGeometry(geometry, [&](const OGRGeometry& piece, const SpatialMetadata& metadata) {
                const auto resolved = physicalMetadata(metadata, ReliefControlKind::depth);
                observeDepthDatum(resolved.datum);
                if (!resolved.datum.known()) return;
                OGRMultiPolygon projected;
                polygon(piece, projected);
                if (projected.IsEmpty()) return;
                auto wkb = encode(Geometry(projected.clone()));
                auto shallow = lower ? chartMetres(*lower, resolved.units) : std::nullopt;
                auto deep = upper ? chartMetres(*upper, resolved.units) : std::nullopt;
                if (shallow && deep && *shallow > *deep) { shallow.reset(); deep.reset(); }
                depthAreas_[index(resolved.datum)].push_back({std::move(wkb), shallow, deep,
                    chartFeatureType(feature, {"DRGARE", "DredgedArea"})});
            }, MetadataQuery{.feature = &feature}, stop_)) mixedWater_ = true;
    }

    void prepareDatumRegions(const OGRGeometry& water) {
        // Partition the bounded water footprint once. Reusing this partition
        // for every mesh prevents overlays for each depth area or grid vertex.
        auto& regions = result_.observations.datumRegions;
        const auto waterBytes = water.WkbSize();
        const auto complete = metadata_.visitGeometry(clip_, [&](const OGRGeometry& piece, const SpatialMetadata& meta) {
            OGRMultiPolygon projected;
            polygon(piece, projected);
            if (projected.IsEmpty() || stop_.stop_requested()) return;
            ResourceReservation workspace;
            if (resources_) {
                auto reservation = resources_->tryReserve(ResourceKind::topology, (projected.WkbSize() + waterBytes) * 8);
                if (!reservation) throw ResourcePressure("ENC relief datum region clipping");
                workspace = std::move(*reservation);
            }
            auto clipped = Geometry(projected.Intersection(&water));
            if (!clipped) throw std::runtime_error("Cannot clip ENC sounding datum region to charted water");
            auto wkb = encode(clipped);
            if (wkb.empty()) return;
            const auto* field = meta.find(MetadataCategory::soundingDatum);
            ReliefDatumRegionStorage region;
            region.wkb = std::move(wkb);
            if (field && field->value()) region.datum = datum(meta, MetadataCategory::soundingDatum);
            observeDepthDatum(region.datum);
            if (field && field->observations.size() == 1 && field->observations.front().ordinal) {
                region.sourceOrdinal = *field->observations.front().ordinal;
            }
            memory_.add(region.wkb.size() * 2 + sizeof(ReliefDatumRegionStorage) * 2);
            regions.push_back(std::move(region));
        }, {}, stop_);
        if (!complete && !stop_.stop_requested()) {
            regions.clear();
            auto wkb = encode(Geometry(water.clone()));
            memory_.add(wkb.size() * 2 + sizeof(ReliefDatumRegionStorage));
            if (!wkb.empty()) regions.push_back({std::move(wkb), {}});
            mixedWater_ = true;
        }
    }

    void filterCoverage(OGRGeometry* coverage, EncReliefObservations& data) {
        if (!coverage) return;
        OGRPreparedGeometryUniquePtr prepared(OGRCreatePreparedGeometry(OGRGeometry::ToHandle(coverage)));
        const auto accepts = [&](OGRGeometry& geometry) {
            return prepared ? OGRPreparedGeometryIntersects(prepared.get(), OGRGeometry::ToHandle(&geometry)) != 0
                            : coverage->Intersects(&geometry);
        };
        std::erase_if(data.controls, [&](const ReliefControl& control) {
            OGRPoint target(control.position.x, control.position.y);
            return stop_.stop_requested() || !accepts(target);
        });
        auto lines = std::exchange(data.shorelines, {});
        for (const auto& segment : lines) {
            if (stop_.stop_requested()) return;
            OGRLineString line;
            line.addPoint(segment.start.x, segment.start.y);
            line.addPoint(segment.end.x, segment.end.y);
            if (!accepts(line)) continue;
            const bool contained = prepared
                ? OGRPreparedGeometryContains(prepared.get(), OGRGeometry::ToHandle(&line)) != 0
                : coverage->Contains(&line);
            if (contained) {
                data.shorelines.push_back(segment);
                continue;
            }
            const Geometry clipped(line.Intersection(coverage));
            if (!clipped) continue;
            geometryParts(*clipped, [&](const OGRGeometry& part) {
                if (wkbFlatten(part.getGeometryType()) != wkbLineString) return;
                const auto& segment = *part.toLineString();
                for (int i = 1; i < segment.getNumPoints(); ++i) {
                    if (data.shorelines.size() == maxShorelines) {
                        throw std::runtime_error("Clipped normalized relief exceeded its shoreline limit");
                    }
                    data.shorelines.push_back({{segment.getX(i - 1), segment.getY(i - 1)},
                                               {segment.getX(i), segment.getY(i)}, 0.0F});
                }
            }, stop_);
        }
    }

    NormalizedReliefPartition& result_;
    const StoredDatasetMetadata& dataset_;
    const SpatialMetadataResolver& metadata_;
    Bounds geographic_;
    OGRPolygon clip_;
    double longitude_;
    std::string scope_;
    double spacing_;
    PartitionMemory memory_;
    std::shared_ptr<ResourceManager> resources_;
    std::stop_token stop_;
    OGRMultiPolygon coverage_, excluded_, land_, water_, unsurveyed_;
    std::map<std::uint16_t, std::vector<harbor::ChartedWaterArea>> depthAreas_;
    std::optional<VerticalDatum> waterDatum_;
    bool mixedWater_{};
};

} // namespace

std::optional<NormalizedReliefPartition> readNormalizedReliefPartition(const DatasetGeneration& generation,
    std::string_view cell, Bounds partition, const std::filesystem::path& raster, std::stop_token stop,
    const std::shared_ptr<ResourceManager>& resources) {
    if (stop.stop_requested()) return std::nullopt;
    const auto bounds = geographicPartition(partition);
    const auto extent = queryExtent(bounds);
    auto reading = std::make_optional<relief_profile::Scope>(relief_profile::Stage::encRead);
    const FeatureStore store(generation.featureDatabase(), FeatureStore::Mode::readOnly, {1024, resources});
    const auto dataset = store.metadata(generation.version());
    if (!dataset || !dataset->recordCount || dataset->metadata.cell != cell) return std::nullopt;
    const SpatialMetadataResolver metadata(store, *dataset, extent, resources, stop);
    reading.reset();
    if (stop.stop_requested()) return std::nullopt;
    if (!metadata.complete()) {
        const auto centre = bounds.center();
        if (metadata.at({centre.x, centre.y}).resourcePressure) throw ResourcePressure("Normalized relief metadata partition");
        throw std::runtime_error("Normalized relief metadata partition is incomplete");
    }
    NormalizedReliefPartition result;
    ReliefPartitionBuilder builder(result, bounds, *dataset, metadata, resources, stop);
    {
        const relief_profile::Scope timer(relief_profile::Stage::encObservations);
        if (!store.visitVersionSpatialRecords(generation.version(), extent, reliefClasses,
                [&](auto ordinal, const auto& record) { builder.record(ordinal, record); }, stop)) return std::nullopt;
        // Refining a mesh is bounded. Let measured positions claim space
        // before generated contour samples, regardless of source order.
        if (!store.visitVersionSpatialRecords(generation.version(), extent, contourClasses,
                [&](auto ordinal, const auto& record) { builder.contour(ordinal, record); }, stop)) return std::nullopt;
    }
    {
        const relief_profile::Scope timer(relief_profile::Stage::encGeometry);
        builder.finish(raster);
    }
    if (stop.stop_requested()) return std::nullopt;
    return result;
}

} // namespace chart
