/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/
#include "enc/osea.hpp"
#include "charts/chart_viewport.hpp"

#include <osea/reader.hpp>
#include <ogr_geometry.h>

#include <charconv>

namespace chart {
namespace {

using osea::Json;
using osea::Path;

osea::Bounds tileBounds(std::string_view cell) {
    const auto parse = [](std::string_view field) {
        std::int32_t value{};
        const auto end = field.data() + field.size();
        const auto result = std::from_chars(field.data(), end, value);
        if (result.ec != std::errc{} || result.ptr != end || value % 2500000 != 0) {
            throw std::runtime_error("Invalid OpenSeaMap cell grid coordinate");
        }
        return value / 1e7;
    };
    const auto separator = cell.find('_');
    if (separator == cell.npos) throw std::runtime_error("Invalid OpenSeaMap cell name");
    const auto west = parse(cell.substr(0, separator));
    const auto south = parse(cell.substr(separator + 1));
    return {west, south, west + .25, south + .25};
}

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
void encodePaths(ChartFeature& record, const std::vector<Path>& paths) {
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
    encode(record, parts.getNumGeometries() == 1 ? *parts.getGeometryRef(0) : parts);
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

void emitFeature(const osea::Feature& f, const osea::Bounds& bounds, const ChartRecordConsumer& consume) {
    ChartFeature record;
    record.sourceType = f.type.starts_with("osea:") ? f.type : "osea:" + f.type;
    record.type = f.type;
    record.sourceId = f.id;
    record.scaleMinimum = f.attributes.value("scaleMinimum", 0u);
    for (const auto& [key, value] : f.attributes.items()) attribute(record.attributes, key, value);
    for (const auto& [key, value] : f.source.items()) {
        record.sourceAttributes.emplace_back(key, value.get<std::string>());
    }
    if (!f.provenance.empty()) record.sourceAttributes.emplace_back("osea:provenance", f.provenance.dump());
    if (!f.visibilityReason.empty()) record.sourceAttributes.emplace_back("osea:visibility", f.visibilityReason);
    for (const auto& link : f.associations) {
        const bool info = link.type == "AdditionalInformation";
        const bool structure = link.type == "StructureEquipment" && f.type.starts_with("Light");
        record.links.push_back({info ? RecordKind::information : RecordKind::feature, {}, link.target,
                                link.type, structure ? "structure" : ""});
    }
    // Only the primary component owns the assembly label. Attached lights
    // still have their own colour, rhythm and sectors.
    // Restrictions and bottom material may be attached to an anchorage or
    // mooring field. The assembly owns one name, but each of these components
    // needs its own portrayal at that location.
    const bool localComponent = f.anchor &&
        (f.type.starts_with("Light") || f.type == "SeabedArea" || f.type == "RestrictedArea" ||
         f.type == "MooringArea" || f.type == "LandElevation") &&
        f.anchor->lonE7 / 1e7 >= bounds[0] && f.anchor->lonE7 / 1e7 < bounds[2] &&
        f.anchor->latE7 / 1e7 >= bounds[1] && f.anchor->latE7 / 1e7 < bounds[3];
    if (f.anchor && (f.ownsSymbol || localComponent)) {
        record.sourceAttributes.emplace_back("osea:anchor", std::vector<std::int64_t>{f.anchor->lonE7, f.anchor->latE7});
        if (!f.ownsSymbol && !f.type.starts_with("Light")) {
            record.sourceAttributes.emplace_back("osea:component", true);
        }
    }
    if (f.ownsSymbol) {
        if (!featureAttribute(record.attributes, "featureName.name") && f.type != "Building") {
            const auto name = f.source.value("seamark:name", f.source.value("name", ""));
            if (!name.empty()) record.attributes.emplace_back("featureName.name", name);
        }
    }
    if (f.type == "LateralBuoy" || f.type == "LateralBeacon") {
        const auto system = f.source.value(f.type == "LateralBuoy" ? "seamark:buoy_lateral:system"
                                                                 : "seamark:beacon_lateral:system", "");
        if (!featureAttribute(record.attributes, "marksNavigationalSystemOf")) {
            record.attributes.emplace_back("marksNavigationalSystemOf", std::int64_t{system == "iala-b" ? 2 : 1});
        }
    }
    encodePaths(record, f.geometry);
    if (f.type == "LightSectored" && f.attributes.contains("sectorCharacteristics")) {
        unsigned count = 0;
        for (const auto& rhythm : f.attributes.at("sectorCharacteristics")) {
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
        if (f.type == "LandArea" && record.scaleMinimum == 0) record.type = "Coastline";
        encodePaths(record, f.realEdges);
        consume(record);
    }
}

} // namespace

DatasetMetadata readOseaRecords(const std::filesystem::path& path, const ChartRecordConsumer& consume,
                                std::stop_token stop) {
    FeatureVocabulary vocabulary;
    DatasetMetadata metadata;
    metadata.cell = path.stem().string();
    metadata.standard = EncStandard::s101;
    metadata.horizontalCrs = "EPSG:4326";
    metadata.producer = "© OpenStreetMap contributors";
    metadata.compilationScale = oseaPortrayalScale;
    metadata.usageBand = chartBandForScale(metadata.compilationScale);
    metadata.sourceAttributes.emplace_back("osea:profile", std::string("Community evaluation data, unknown depth"));
    const auto b = tileBounds(metadata.cell);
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

    // Persist one full-resolution, scale-independent mesh. The renderer
    // applies each row's inclusive SCAMIN when zooming without a new decode.
    const osea::Tile tile{path, 0, 0, {}, path.filename().string(), b, b};
    osea::read(tile, {}, [&](osea::Feature&& row) { emitFeature(row, b, consume); }, {}, stop);
    return metadata;
}

} // namespace chart
