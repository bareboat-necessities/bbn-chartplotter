/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/
#include "enc/osea.hpp"
#include "charts/chart_viewport.hpp"

#include <osea/reader.hpp>
#include <geos_c.h>
#include <ogr_geometry.h>


namespace chart {
namespace {

using osea::Json;
using osea::Path;

void encode(ChartFeature& record, const OGRGeometry& geometry) {
    OGREnvelope box;
    geometry.getEnvelope(&box);
    record.bounds = FeatureBounds{box.MinX, box.MinY, box.MaxX, box.MaxY};
    record.geometry.resize(geometry.WkbSize());
    if (geometry.exportToWkb(wkbNDR, record.geometry.data(), wkbVariantIso) != OGRERR_NONE) {
        throw std::runtime_error("Cannot encode OpenSeaMap geometry");
    }
}

// A ring following an exterior belongs to that shell, even when the
// next exterior is an island inside one of its holes.
bool encodePaths(ChartFeature& record, const std::vector<Path>& paths, const FeatureBounds* window = nullptr) {
    OGRGeometryCollection parts;
    OGRPolygon* polygon = nullptr;
    for (const auto& path : paths) {
        const auto add = [&](OGRLineString& curve) {
            for (const auto& p : path.points) curve.addPoint(p.lonE7 / 1e7, p.latE7 / 1e7);
        };
        if (path.kind == Path::point) {
            const auto p = path.points.front();
            parts.addGeometryDirectly(new OGRPoint(p.lonE7 / 1e7, p.latE7 / 1e7));
            polygon = nullptr;
        } else if (path.kind == Path::line) {
            auto line = std::make_unique<OGRLineString>();
            add(*line);
            parts.addGeometryDirectly(line.release());
            polygon = nullptr;
        } else {
            if (path.kind == Path::exterior) {
                polygon = new OGRPolygon();
                parts.addGeometryDirectly(polygon);
            }
            if (!polygon) throw std::runtime_error("OpenSeaMap interior ring without an exterior");
            auto ring = std::make_unique<OGRLinearRing>();
            add(*ring);
            polygon->addRingDirectly(ring.release());
        }
    }
    if (parts.IsEmpty()) throw std::runtime_error("Empty OpenSeaMap geometry");
    const auto& geometry = parts.getNumGeometries() == 1 ? *parts.getGeometryRef(0) : parts;
    if (!window) {
        encode(record, geometry);
        return true;
    }
    // A single land or water surface can span the whole tile, with hundreds
    // of thousands of vertices. Clip the fill and the supplied real edges
    // independently so the page boundary never becomes a coastline.
    const std::unique_ptr<GEOSContextHandle_HS, decltype(&GEOS_finish_r)> context(GEOS_init_r(), GEOS_finish_r);
    const auto ctx = context.get();
    if (!ctx) throw std::runtime_error("Cannot initialize OpenSeaMap clipping");
    const auto release = [ctx](GEOSGeometry* shape) { GEOSGeom_destroy_r(ctx, shape); };
    using Shape = std::unique_ptr<GEOSGeometry, decltype(release)>;
    const Shape input(geometry.exportToGEOS(ctx), release);
    if (!input) throw std::runtime_error("Cannot convert OpenSeaMap surface");
    const Shape clipped(GEOSClipByRect_r(ctx, input.get(), window->minX, window->minY, window->maxX, window->maxY), release);
    if (!clipped) throw std::runtime_error("Cannot clip OpenSeaMap surface");
    if (GEOSisEmpty_r(ctx, clipped.get()) == 1) return false;
    std::unique_ptr<OGRGeometry> output(OGRGeometryFactory::createFromGEOS(ctx, clipped.get()));
    if (!output) throw std::runtime_error("Cannot convert clipped OpenSeaMap surface");
    encode(record, *output);
    return true;
}

// Reuse the native S-101 attribute paths and retain nulls, repeated
// complex values and unmapped extension fields for inspection.
void attribute(std::vector<FeatureAttribute>& fields, const std::string& name, const Json& value) {
    if (value.is_object()) {
        for (const auto& [key, child] : value.items()) attribute(fields, name + "." + key, child);
    } else if (value.is_array()) {
        if (std::ranges::all_of(value, [](const Json& v) { return v.is_number_integer(); })) {
            fields.emplace_back(name, value.get<std::vector<std::int64_t>>());
        } else if (std::ranges::all_of(value, [](const Json& v) { return v.is_string(); })) {
            fields.emplace_back(name, value.get<std::vector<std::string>>());
        } else {
            for (std::size_t i = 0; i < value.size(); ++i) {
                attribute(fields, i ? name + "[" + std::to_string(i) + "]" : name, value.at(i));
            }
        }
    } else if (value.is_boolean()) fields.emplace_back(name, value.get<bool>());
    else if (value.is_number_integer()) fields.emplace_back(name, value.get<std::int64_t>());
    else if (value.is_number()) fields.emplace_back(name, value.get<double>());
    else if (value.is_string()) fields.emplace_back(name, value.get<std::string>());
    else fields.emplace_back(name, std::monostate{});
}

void emitFeature(const osea::Feature& f, const osea::Bounds& bounds, const ChartRecordConsumer& consume,
                 const std::optional<OseaWindow>& window) {
    using Class = osea::vocabulary::Class;
    using Association = osea::vocabulary::Association;
    using Attribute = osea::vocabulary::Attribute;
    using Source = osea::vocabulary::Source;
    using osea::vocabulary::spelling;
    ChartFeature record;
    record.sourceType = f.type.starts_with("osea:") ? f.type : "osea:" + f.type;
    record.type = f.type;
    record.sourceId = f.id;
    record.scaleMinimum = f.attributes.value(spelling(Attribute::KScaleMinimum), 0u);
    for (const auto& [key, value] : f.attributes.items()) attribute(record.attributes, key, value);
    for (const auto& [key, value] : f.source.items()) {
        record.sourceAttributes.emplace_back(key, value.get<std::string>());
    }
    if (!f.provenance.empty()) record.sourceAttributes.emplace_back("osea:provenance", f.provenance.dump());
    if (!f.visibilityReason.empty()) record.sourceAttributes.emplace_back("osea:visibility", f.visibilityReason);
    for (const auto& link : f.associations) {
        const bool info = link.code == Association::KAdditionalInformation;
        const bool structure = link.code == Association::KStructureEquipment && f.type.starts_with("Light");
        record.links.push_back({info ? RecordKind::information : RecordKind::feature, {}, link.target,
                                link.type, structure ? "structure" : ""});
    }
    // Keep each component in the tile containing the assembly anchor. The
    // primary component supplies the name, lights retain their own sectors.
    const bool localComponent = f.anchor &&
        (oseaPointEquipment(f.type) || f.classCode == Class::KSeabedArea || f.classCode == Class::KRestrictedArea ||
         f.classCode == Class::KMooringArea || f.classCode == Class::KLandElevation) &&
        f.anchor->lonE7 / 1e7 >= bounds[0] && f.anchor->lonE7 / 1e7 < bounds[2] &&
        f.anchor->latE7 / 1e7 >= bounds[1] && f.anchor->latE7 / 1e7 < bounds[3];
    if (f.anchor && (f.ownsSymbol || localComponent)) {
        record.sourceAttributes.emplace_back("osea:anchor", std::vector<std::int64_t>{f.anchor->lonE7, f.anchor->latE7});
        if (!f.ownsSymbol && !f.type.starts_with("Light")) {
            record.sourceAttributes.emplace_back("osea:component", true);
        }
    }
    if (f.ownsSymbol) {
        if (!featureAttribute(record.attributes, "featureName.name") && f.classCode != Class::KBuilding) {
            const auto name = f.source.value(spelling(Source::KSeamark_name),
                                             f.source.value(spelling(Source::KName), ""));
            if (!name.empty()) record.attributes.emplace_back("featureName.name", name);
        }
    }
    if (f.classCode == Class::KLateralBuoy || f.classCode == Class::KLateralBeacon) {
        const auto system = f.source.value(f.classCode == Class::KLateralBuoy ? "seamark:buoy_lateral:system"
                                                                 : "seamark:beacon_lateral:system", "");
        if (!featureAttribute(record.attributes, "marksNavigationalSystemOf")) {
            record.attributes.emplace_back("marksNavigationalSystemOf", std::int64_t{system == "iala-b" ? 2 : 1});
        }
    }
    const bool surface = f.classCode == Class::KLandArea || f.classCode == Class::KUnsurveyedArea;
    const auto* clip = surface && window ? &window->bounds : nullptr;
    if (!encodePaths(record, f.geometry, clip)) return;
    if (f.classCode == Class::KLightSectored && f.attributes.contains(spelling(Attribute::KSectorCharacteristics))) {
        unsigned count = 0;
        for (const auto& rhythm : f.attributes.at(spelling(Attribute::KSectorCharacteristics))) {
            if (!rhythm.contains("lightSector")) continue;
            for (const auto& sector : rhythm.at("lightSector")) {
                auto part = record;
                if (count++) part.sourceId += "/" + std::to_string(count);
                for (const auto key : {"lightCharacteristic", "signalPeriod", "signalGroup"}) {
                    if (rhythm.contains(key)) attribute(part.attributes, std::string("rhythmOfLight.") + key, rhythm.at(key));
                }
                for (const auto key : {"colour", "valueOfNominalRange"}) {
                    if (sector.contains(key)) attribute(part.attributes, key, sector.at(key));
                }
                if (sector.contains("sectorLimit")) {
                    const auto& limits = sector.at("sectorLimit");
                    for (const auto key : {"sectorLimitOne", "sectorLimitTwo"}) {
                        if (limits.contains(key) && limits.at(key).contains("sectorBearing")) {
                            attribute(part.attributes, std::string("sectorLimit.") + key, limits.at(key).at("sectorBearing"));
                        }
                    }
                }
                consume(part);
            }
        }
        if (!count) consume(record);
    } else {
        consume(record);
    }
    if (!f.realEdges.empty()) {
        // Clipping creates synthetic seams. The real edges are a separate
        // line record so no implicit polygon outline can draw a grid.
        record.sourceId += "/boundary";
        record.sourceType = "osea:boundary";
        if (f.classCode == Class::KLandArea && record.scaleMinimum == 0) record.type = "Coastline";
        if (encodePaths(record, f.realEdges, clip)) consume(record);
    }
}

} // namespace

std::size_t oseaDecoderReservation(std::size_t wholeCellEstimate) {
    // OSEA spools each record before advancing to the next frame. Estimate
    // one compressed input, the Zstd window and one decoded frame, with the
    // same 6x working allowance as the chart loader for geometry conversion,
    // feature attributes and spool buffers. Keep small cells inexpensive.
    constexpr osea::Limits limits;
    constexpr auto frame = std::max(limits.surfaceBytes, limits.blockBytes);
    constexpr std::size_t streaming = limits.blockBytes + (1ULL << limits.windowLog) + frame + 6 * frame;
    return std::min(wholeCellEstimate, streaming);
}

DatasetMetadata readOseaRecords(const std::filesystem::path& path, const ChartRecordConsumer& consume,
                                std::stop_token stop, std::optional<OseaWindow> window) {
    FeatureVocabulary vocabulary;
    DatasetMetadata metadata;
    metadata.cell = path.stem().string();
    metadata.standard = EncStandard::s101;
    metadata.horizontalCrs = "EPSG:4326";
    metadata.producer = osea::producerName;
    auto tile = osea::tileIdentity(path.filename().string());
    tile.file = path;
    metadata.usageBand = tile.band;
    metadata.compilationScale = osea::bands.at(tile.band - 1).scale;
    metadata.sourceAttributes.emplace_back("osea:profile", std::string("Community evaluation data, unknown depth"));
    const auto& b = tile.bounds;
    OGRLinearRing ring;
    ring.addPoint(b[0], b[1]);
    ring.addPoint(b[2], b[1]);
    ring.addPoint(b[2], b[3]);
    ring.addPoint(b[0], b[3]);
    ring.closeRings();
    OGRPolygon polygon;
    polygon.addRing(&ring);
    ChartFeature coverage;
    coverage.type = "DataCoverage";
    coverage.sourceType = "osea:DataCoverage";
    coverage.sourceId = metadata.cell + "/coverage";
    encode(coverage, polygon);
    consume(coverage);

    // The pack selected the surface. Keep inclusive SCAMIN for zooming within this band.
    osea::Query query;
    if (window) {
        const auto& b = window->bounds;
        query.bounds = {b.minX, b.minY, b.maxX, b.maxY};
        query.scale = window->scale;
    }
    osea::read(tile, query, [&](osea::Feature&& row) { emitFeature(row, b, consume, window); }, {}, stop);
    return metadata;
}

} // namespace chart
