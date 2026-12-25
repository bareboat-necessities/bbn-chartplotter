/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/
#include "enc/osea.hpp"
#include "charts/chart_viewport.hpp"
#include "serde/binary.hpp"

#include <osea/reader.hpp>
#include <osea/hydro.hpp>
#include <fstream>
#include <geos_c.h>
#include <ogr_geometry.h>
#include <ogr_api.h>

#include <unordered_map>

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

// A surface block covers the entire cell. Cull disjoint paths before allocating
// WKB and GEOS objects for a page. A ring with no vertex inside the page can
// still enclose it, so test the envelope and leave exact clipping to GEOS.
void selectPaths(std::vector<Path>& paths, const FeatureBounds& window) {
    const auto overlaps = [&](const Path& path) {
        auto lo = path.points.front(), hi = lo;
        for (const auto p : path.points) {
            lo.lonE7 = std::min(lo.lonE7, p.lonE7);
            lo.latE7 = std::min(lo.latE7, p.latE7);
            hi.lonE7 = std::max(hi.lonE7, p.lonE7);
            hi.latE7 = std::max(hi.latE7, p.latE7);
        }
        return lo.lonE7 / 1e7 <= window.maxX && hi.lonE7 / 1e7 >= window.minX &&
               lo.latE7 / 1e7 <= window.maxY && hi.latE7 / 1e7 >= window.minY;
    };
    std::size_t kept = 0;
    bool keepShell = false;
    for (auto& path : paths) {
        if (path.kind != Path::hole) keepShell = overlaps(path);
        if (!keepShell || (path.kind == Path::hole && !overlaps(path))) continue;
        if (&paths[kept] != &path) paths[kept] = std::move(path);
        ++kept;
    }
    paths.resize(kept);
}

// The OSEA reader has validated path kinds, ring closure and a four-million
// point limit per frame. Write 2D little-endian ISO WKB straight from those
// paths instead of holding a second tree of double coordinates in GDAL.
bool encodePaths(ChartFeature& record, std::vector<Path> paths, const FeatureBounds* window) {
    if (window) {
        selectPaths(paths, *window);
        if (paths.empty()) return false;
    }
    std::uint32_t parts = 0;
    std::size_t size = 0;
    for (const auto& path : paths) {
        if (path.kind != Path::hole) {
            ++parts;
            size += 5; // byte order and geometry type
        }
        if (path.kind == Path::exterior) size += 4; // number of rings
        if (path.kind != Path::point) size += 4; // number of positions
        size += path.points.size() * 2 * sizeof(double);
    }
    if (!parts) throw std::runtime_error("Empty OpenSeaMap geometry");
    auto& wkb = record.geometry;
    wkb.clear();
    if (parts > 1) size += 9;
    // The boundary can be slightly larger than the fill. Never copy or hold
    // two cell-sized allocations when replacing the geometry.
    if (size > wkb.capacity()) {
        std::vector<std::uint8_t>().swap(wkb);
        wkb.reserve(size);
    }
    const auto header = [&](OGRwkbGeometryType type) {
        wkb.push_back(wkbNDR);
        serde::append(wkb, static_cast<std::uint32_t>(type));
    };
    if (parts > 1) {
        header(wkbGeometryCollection);
        serde::append(wkb, parts);
    }
    Bounds box;
    for (std::size_t i = 0; i < paths.size(); ++i) {
        const auto& path = paths[i];
        if (path.kind == Path::point) header(wkbPoint);
        else if (path.kind == Path::line) header(wkbLineString);
        else if (path.kind == Path::exterior) {
            header(wkbPolygon);
            // Interior rings belong to the immediately preceding shell.
            auto end = i + 1;
            while (end < paths.size() && paths[end].kind == Path::hole) ++end;
            serde::append(wkb, static_cast<std::uint32_t>(end - i));
        }
        if (path.kind != Path::point) serde::append(wkb, static_cast<std::uint32_t>(path.points.size()));
        for (const auto& p : path.points) {
            const Point point{p.lonE7 / 1e7, p.latE7 / 1e7};
            box.include(point);
            serde::append(wkb, point.x);
            serde::append(wkb, point.y);
        }
    }
    record.bounds = FeatureBounds{box.west, box.south, box.east, box.north};
    if (!window) return true;
    paths.clear();
    // A single land or water surface can span the whole tile, with hundreds
    // of thousands of vertices. Clip the fill and the supplied real edges
    // independently so the page boundary never becomes a coastline.
    const std::unique_ptr<GEOSContextHandle_HS, decltype(&GEOS_finish_r)> context(GEOS_init_r(), GEOS_finish_r);
    const auto ctx = context.get();
    if (!ctx) throw std::runtime_error("Cannot initialize OpenSeaMap clipping");
    const auto release = [ctx](GEOSGeometry* shape) { GEOSGeom_destroy_r(ctx, shape); };
    using Shape = std::unique_ptr<GEOSGeometry, decltype(release)>;
    const Shape input(GEOSGeomFromWKB_buf_r(ctx, wkb.data(), wkb.size()), release);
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

std::size_t hydroFrameLength(std::istream& in) {
    namespace h = osea::hydro;
    h::Bytes prefix;
    do {
        const auto byte = in.get();
        h::check(byte != std::char_traits<char>::eof() && prefix.size() < 5);
        prefix.push_back(static_cast<std::uint8_t>(byte));
    } while (prefix.back() & 128);
    return h::Cursor{prefix}.number(34u << 20);
}

// Keep each multipoint as one feature throughout spooling and indexing.
// The native portrayal and navigation queries both read its individual Z values.
// Keep the independently distributed raster vectors intact. Use the
// exact local chart surface (including island holes) only at import time.
class WaterMask {
    OGRMultiPolygon polygons;
    std::unique_ptr<OGRGeometry> repaired;
    OGRPreparedGeometryUniquePtr index;
public:
    void add(const ChartFeature& record) {
        OGRGeometry* raw{};
        if (OGRGeometryFactory::createFromWkb(record.geometry.data(), nullptr, &raw,
                record.geometry.size(), wkbVariantIso) != OGRERR_NONE)
            throw std::runtime_error("Cannot read OSEA water mask");
        std::unique_ptr<OGRGeometry> geometry(raw);
        if (const auto* parts = dynamic_cast<const OGRGeometryCollection*>(raw)) {
            for (auto* part : *parts) addPolygon(part);
        } else addPolygon(raw);
    }

    bool encodeWet(ChartFeature& feature, OGRGeometry& input) {
        if (polygons.IsEmpty()) return false;
        if (!index) {
            if (!polygons.IsValid()) {
                repaired.reset(polygons.MakeValid());
                if (!repaired) throw std::runtime_error("Invalid OSEA water mask");
            }
            index.reset(OGRCreatePreparedGeometry(OGRGeometry::ToHandle(mask())));
            if (!index) throw std::runtime_error("Cannot index OSEA water mask");
        }
        const auto handle = OGRGeometry::ToHandle(&input);
        if (OGRPreparedGeometryContains(index.get(), handle)) {
            encode(feature, input);
            return true;
        }
        if (!OGRPreparedGeometryIntersects(index.get(), handle)) return false;
        std::unique_ptr<OGRGeometry> wet(input.Intersection(mask()));
        if (!wet) throw std::runtime_error("Cannot clip modeled depth to OSEA water");
        if (wet->IsEmpty() || wet->getDimension() != input.getDimension()) return false;
        if (wkbFlatten(wet->getGeometryType()) == wkbGeometryCollection) {
            wet.reset(OGRGeometryFactory::removeLowerDimensionSubGeoms(wet.get()));
            if (!wet || wet->IsEmpty()) return false;
        }
        encode(feature, *wet);
        return true;
    }
private:
    OGRGeometry* mask() { return repaired ? repaired.get() : &polygons; }
    void addPolygon(const OGRGeometry* part) {
        if (polygons.addGeometry(part) != OGRERR_NONE)
            throw std::runtime_error("Invalid OSEA water polygon");
    }
};

// Modeled depths belong to the whole chart. Keep them for as long as the chart
// is on screen, including the zoom hysteresis that delays the broader band.
unsigned modeledDepthScale(unsigned band, unsigned scaleMinimum) {
    if (band < 2 || scaleMinimum == 0) return scaleMinimum;
    const auto limit = std::ceil(osea::bands.at(band - 2).floor * (1 + chartBandHysteresis));
    return std::max(scaleMinimum, static_cast<unsigned>(limit));
}

void emitHydro(WaterMask& water, const std::filesystem::path& file, const osea::Tile& tile, DatasetMetadata& metadata,
               const ChartRecordConsumer& consume, const std::optional<OseaWindow>& window,
               std::stop_token stop, const std::string& depthTile) {
    namespace h = osea::hydro;
    std::ifstream in(file, std::ios::binary);
    // Standalone tiles have no catalog to enforce the coarse-band policy.
    const bool detail = depthTile.empty() && (osea::detailViews & osea::bandBit(tile.band)) != 0;
    h::check(in.good() && std::filesystem::file_size(file) <= ((detail ? 128u : 4u) << 20));
    auto b = tile.bounds;
    if (!depthTile.empty()) {
        const auto parent = osea::tileIdentity(depthTile);
        const auto& p = parent.bounds;
        h::check(parent.band == oseaContextBand(tile.band) &&
                 p[0] <= b[0] && p[1] <= b[1] && p[2] >= b[2] && p[3] >= b[3]);
        metadata.sourceAttributes.emplace_back("osea:contextTile", depthTile);
        b = p; // Validate against the original frame before local water clipping.
    }
    auto intersects = [&](double x, double y) {
        return !window || (x >= window->bounds.minX && x <= window->bounds.maxX &&
                           y >= window->bounds.minY && y <= window->bounds.maxY);
    };
    std::size_t ordinal = 0;
    std::unordered_map<std::string,std::int64_t> sources;
    std::optional<std::string> commonDatum;
    bool mixed = false;
    bool skippedSurvey = false;
    while (in.peek() != std::char_traits<char>::eof()) {
        if (stop.stop_requested()) throw std::runtime_error("OSEA depth import cancelled");
        h::Bytes bytes(hydroFrameLength(in));
        h::check(bool(in.read(reinterpret_cast<char*>(bytes.data()), bytes.size())));
        auto block = h::decode(bytes);
        const auto factor = h::validate(block.source);
        h::check(detail || block.source.at("kind") == "modeled");
        if (block.source.at("kind")=="modeled") {
            h::check(block.points.empty() && block.source.at("navigationSuitable")==false &&
                     block.source.contains("dataset") && block.source.contains("processingSha256"));
            for (const auto& shape:block.shapes)
                h::check(shape.attributes.at("layer")==(shape.polygon?"DEPARE":"DEPCNT"));
        }
        if (block.source.value("dataset","")=="PANGAEA.898407") {
            h::check(block.shapes.empty() && block.source.value("country","")=="DE");
#ifndef OSEA_GERMAN_SOUNDINGS
            skippedSurvey = true;
            continue;
#endif
        }
        // The exchange-set header belongs to the dataset. Repeating its
        // fields on every contour also repeats them in the full-text index.
        auto header = block.source;
        header.erase("attributes");
        header.erase("lonE9_latE8_residuals_UTM32cm_timeMs"); // preserved in the immutable pack
        const auto [source, fresh] = sources.try_emplace(header.dump(), sources.size());
        if (fresh) {
            h::check(sources.size() <= 4096);
            attribute(metadata.sourceAttributes, "osea:source[" + std::to_string(source->second) + "]", header);
        }
        metadata.depthUnits = "m";
        if (!commonDatum) commonDatum = header.at("datum").get<std::string>();
        if (header.at("datum") != *commonDatum) mixed = true;
        const auto publisher = header.at("source").get<std::string>();
        auto record = [&](const std::string& type, const Json& attrs) {
            ChartFeature f;
            f.sourceId = tile.id + "/depth/" + std::to_string(ordinal++);
            f.type = type;
            f.sourceType = "osea:" + type;
            f.sourceAttributes.emplace_back("osea:sourceIndex",source->second);
            f.sourceAttributes.emplace_back("osea:datum",header.at("datum").get<std::string>());
            const bool modeled = header.at("kind")=="modeled";
            if (!modeled) {
                f.sourceAttributes.emplace_back("osea:restrictions",header.at("restrictions").get<std::string>());
                f.attributes.emplace_back("sourceIndication.source",publisher);
            }
            if (modeled) {
                // The complete survey record belongs to the shared dataset header.
                f.conversion = Conversion::modeledDepth;
                f.sourceAttributes.emplace_back("osea:kind",std::string("modeled"));
            } else if (header.at("kind")=="interpolated" || header.at("kind")=="measured") {
                f.sourceAttributes.emplace_back("osea:kind",header.at("kind").get<std::string>());
                f.sourceAttributes.emplace_back("osea:survey",header.at("survey").get<std::string>());
                f.sourceAttributes.emplace_back("osea:quality",header.at("quality").get<std::string>());
            }
            for (const auto& [key,value] : attrs.items()) attribute(f.sourceAttributes,key,value);
            if (block.source.contains("dsid") && block.source.at("dsid").contains("DSPM_SDAT")) {
                auto code = std::stoll(block.source.at("dsid").at("DSPM_SDAT").get<std::string>());
                if (code > 0) f.attributes.emplace_back("sourceVerticalCrs", std::int64_t(code));
            }
            if (attrs.contains("EXPSOU"))
                f.attributes.emplace_back("expositionOfSounding",
                    std::int64_t(std::stoll(attrs.at("EXPSOU").get<std::string>())));
            if (attrs.contains("SCAMIN")) {
                const auto n = std::stoll(attrs.at("SCAMIN").get<std::string>());
                h::check(n >= 0 && n <= INT32_MAX);
                f.scaleMinimum = static_cast<unsigned>(n);
                if (modeled) f.scaleMinimum = modeledDepthScale(tile.band, f.scaleMinimum);
            }
            for (auto [from,to] : {std::pair{"DRVAL1","depthRangeMinimumValue"},
                                    {"DRVAL2","depthRangeMaximumValue"},{"VALDCO","valueOfDepthContour"}}) {
                if (!attrs.contains(from)) continue;
                const auto v = std::stod(attrs.at(from).get<std::string>());
                h::check(std::isfinite(v) && std::abs(v) <= 12000);
                f.attributes.emplace_back(to,v);
            }
            return f;
        };
        if (!block.points.empty()) {
            auto f = record("Sounding", block.source.at("attributes"));
            normalizeOseaSoundingCodes(f);
            if (header.value("dataset","")=="PANGAEA.898407")
                f.sourceAttributes.emplace_back("osea:dataset",std::string("PANGAEA.898407"));
            OGRMultiPoint points;
            for (auto p : block.points) {
                const double x = p[0]/1e7, y = p[1]/1e7;
                h::check(x >= b[0] && x < b[2] && y >= b[1] && y < b[3]);
                if (intersects(x,y)) {
                    OGRPoint point(x,y,double(p[2])/factor);
                    h::check(points.addGeometry(&point) == OGRERR_NONE);
                }
            }
            if (!points.IsEmpty()) {
                encode(f,points);
                consume(f);
            }
        }
        for (const auto& s : block.shapes) {
            if (stop.stop_requested()) throw std::runtime_error("OSEA depth import cancelled");
            auto layer = s.attributes.at("layer").get<std::string>();
            if (layer == "M_COVR") continue; // Hydrographic coverage never changes chart ownership.
            const auto type = layer=="DEPARE" ? "DepthArea" : layer=="DEPCNT" ? "DepthContour" :
                layer=="DRGARE" ? "DredgedArea" : layer=="UNSARE" ? "UnsurveyedArea" :
                layer=="M_QUAL" ? "QualityOfBathymetricData" : "QualityOfSurvey";
            auto f = record(type,s.attributes);
            OGRPolygon polygon;
            OGRMultiLineString lines;
            for (const auto& path : s.paths) {
                OGRLineString line;
                OGRLinearRing ring;
                for (auto [x,y] : path) {
                    h::check(x/1e7 >= b[0] && x/1e7 <= b[2] && y/1e7 >= b[1] && y/1e7 <= b[3]);
                    if (s.polygon) ring.addPoint(x/1e7,y/1e7);
                    else line.addPoint(x/1e7,y/1e7);
                }
                if (s.polygon) h::check(polygon.addRing(&ring) == OGRERR_NONE);
                else h::check(lines.addGeometry(&line) == OGRERR_NONE);
            }
            OGRGeometry* geometry = &polygon;
            if (!s.polygon) {
                geometry = &lines;
                if (lines.getNumGeometries()==1) geometry = lines.getGeometryRef(0);
            }
            if (block.source.at("kind")=="modeled") {
                if (!depthTile.empty()) {
                    OGREnvelope box;
                    geometry->getEnvelope(&box);
                    const auto& t = tile.bounds;
                    if (box.MaxX < t[0] || box.MaxY < t[1] || box.MinX > t[2] || box.MinY > t[3]) continue;
                }
                if (!water.encodeWet(f,*geometry)) continue;
            } else encode(f,*geometry);
            if (!window || (f.bounds->minX <= window->bounds.maxX && f.bounds->maxX >= window->bounds.minX &&
                            f.bounds->minY <= window->bounds.maxY && f.bounds->maxY >= window->bounds.minY)) consume(f);
        }
    }
    h::check(in.eof() && !in.bad());
    if (!commonDatum && skippedSurvey) return;
    h::check(commonDatum.has_value());
    metadata.sourceAttributes.emplace_back("osea:depth", std::string("Partial depths, evaluation only"));
    if (!mixed && *commonDatum != "unknown" && *commonDatum != "Unverified survey reference" &&
        !commonDatum->ends_with(", unverified"))
        metadata.depthDatum = *commonDatum;
    if (mixed) metadata.sourceAttributes.emplace_back("osea:mixedDatums",true);
}

struct ClassNames {
    FeatureName source, type;
    explicit ClassNames(const std::string& name)
        : source(name.starts_with("osea:") ? name : "osea:" + name), type(name) {}
};
using Classes = std::unordered_map<osea::vocabulary::Class, ClassNames>;

void emitFeature(osea::Feature& f, Classes& classes, const osea::Bounds& bounds, const ChartRecordConsumer& consume,
                 const std::optional<OseaWindow>& window) {
    using Class = osea::vocabulary::Class;
    using Association = osea::vocabulary::Association;
    using Attribute = osea::vocabulary::Attribute;
    using Source = osea::vocabulary::Source;
    using osea::vocabulary::spelling;
    ChartFeature record;
    // Only known wire classes share an entry. Literal extension names must
    // stay distinct, even when many different names occur in a single tile.
    if (f.classCode == Class::Literal) {
        record.sourceType = f.type.starts_with("osea:") ? f.type : "osea:" + f.type;
        record.type = f.type;
    } else {
        const auto& names = classes.try_emplace(f.classCode, f.type).first->second;
        record.sourceType = names.source;
        record.type = names.type;
    }
    record.sourceId = std::move(f.id);
    record.attributes.reserve(f.attributes.size() + f.ownsSymbol);
    record.sourceAttributes.reserve(f.source.size() + f.provenance.is_number_unsigned() +
                                    f.anchor.has_value());
    record.links.reserve(f.associations.size());
    record.scaleMinimum = f.attributes.value(spelling(Attribute::KScaleMinimum), 0u);
    for (const auto& [key, value] : f.attributes.items()) attribute(record.attributes, key, value);
    for (const auto& [key, value] : f.source.items()) {
        record.sourceAttributes.emplace_back(key, value.get<std::string>());
    }
    if (f.provenance.is_number_unsigned()) record.sourceAttributes.emplace_back("osea:timestamp", f.provenance.get<std::int64_t>());
    for (const auto& link : f.associations) {
        const bool info = link.code == Association::KAdditionalInformation;
        const bool structure = link.code == Association::KStructureEquipment && f.type.starts_with("Light");
        record.links.push_back({info ? RecordKind::information : RecordKind::feature, {}, link.target,
                                link.type, structure ? "structure" : ""});
    }
    // Keep each component in the tile containing the assembly anchor. The
    // primary component supplies the name, lights retain their own sectors.
    const bool localComponent = f.anchor &&
        (oseaPointEquipment(f.type) || f.type.starts_with("osea:") || f.classCode == Class::KSeabedArea || f.classCode == Class::KRestrictedArea ||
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
    if (!encodePaths(record, std::move(f.geometry), clip)) return;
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
        if (encodePaths(record, std::move(f.realEdges), clip)) consume(record);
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

std::size_t oseaDepthReservation(const std::filesystem::path& depth, std::stop_token stop) {
    namespace h = osea::hydro;
    std::size_t peak{};
    const auto size = std::filesystem::file_size(depth);
    h::check(size > 0 && size <= (128u << 20));
    std::ifstream in(depth, std::ios::binary);
    h::check(in.good());
    // Geography and hydro frames are consumed sequentially. Read only the
    // frame headers, accounting for compressed input, decoded bytes and
    // the same 6x conversion allowance used for geometry and spool buffers.
    while (in.peek() != std::char_traits<char>::eof()) {
        if (stop.stop_requested()) throw std::runtime_error("OSEA depth admission cancelled");
        const auto length = hydroFrameLength(in);
        const auto start = static_cast<std::streamoff>(in.tellg());
        h::check(start >= 0 && static_cast<std::uintmax_t>(start) + length <= size);
        std::array<char, 18> header{}; // maximum Zstandard frame header
        const auto count = std::min(header.size(), length);
        h::check(bool(in.read(header.data(), count)));
        const auto decoded = ZSTD_getFrameContentSize(header.data(), count);
        h::check(decoded >= 3 && decoded <= (32u << 20));
        peak = std::max(peak, hydroFrameBudget(length, decoded));
        in.seekg(start + static_cast<std::streamoff>(length));
        h::check(in.good());
    }
    h::check(in.eof() && !in.bad());
    return peak;
}

std::size_t oseaPreparationReservation(const std::filesystem::path& tile, std::size_t estimate,
                                       std::stop_token stop) {
    auto depth = tile;
    depth.replace_extension(".oh7");
    const auto geography = oseaDecoderReservation(estimate);
    if (!std::filesystem::is_regular_file(depth)) return geography;
    return std::max(geography, oseaDepthReservation(depth, stop));
}

bool isOseaDataset(const DatasetMetadata& metadata) { return metadata.producer == osea::producerName; }

bool isNativeS101(const DatasetMetadata& metadata) {
    return metadata.standard == EncStandard::s101 && !isOseaDataset(metadata);
}

DatasetMetadata readOseaRecords(const std::filesystem::path& path, const ChartRecordConsumer& consume,
                                std::stop_token stop, std::optional<OseaWindow> window,
                                const std::string& depthTile) {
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
    metadata.sourceAttributes.emplace_back("osea:profile", std::string("Community evaluation data, unknown depth outside charted areas"));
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
    Classes classes;
    auto depth = path;
    depth.replace_extension(".oh7");
    const bool supplemented = std::filesystem::is_regular_file(depth);
    WaterMask water;
    const ChartRecordConsumer collect = [&](const ChartFeature& record) {
        if (record.type == "UnsurveyedArea" && !record.scaleMinimum && record.sourceType != "osea:boundary")
            water.add(record);
        consume(record);
    };
    osea::read(tile, query, [&](osea::Feature&& row) {
        emitFeature(row, classes, b, supplemented && row.classCode == osea::vocabulary::Class::KUnsurveyedArea
                    ? collect : consume, window);
    }, {}, stop);
    if (supplemented) emitHydro(water,depth,tile,metadata,consume,window,stop,depthTile);
    return metadata;
}

} // namespace chart
