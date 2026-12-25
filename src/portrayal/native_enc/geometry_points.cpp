/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "enc/s101_text.hpp"
#include "portrayal/osea_water.hpp"
#include "portrayal/native_enc/detail.hpp"

namespace chart {

namespace native_enc_detail {

void GeometryReader::record_coverage(const OGRPolygon& source, bool included) {
    OGRPolygon projected;
    const auto* exterior = source.getExteriorRing();
    if (!exterior || !add_projected_ring(projected, *exterior, true)) {
        throw std::runtime_error("Invalid S-57 coverage boundary");
    }
    for (int i = 0; i < source.getNumInteriorRings(); ++i) {
        if (!add_projected_ring(projected, *source.getInteriorRing(i), true)) {
            throw std::runtime_error("Invalid S-57 coverage hole");
        }
    }
    std::vector<std::uint8_t> bytes(projected.WkbSize());
    const OGRGeometry& geometry = projected;
    if (geometry.exportToWkb(wkbNDR, bytes.data()) != OGRERR_NONE) {
        throw std::runtime_error("Cannot encode S-57 coverage geometry");
    }
    if (consumer_ && consumer_->coverage) consumer_->coverage(included, bytes);
    else if (layout_) (included ? layout_->data_coverage : layout_->no_data_coverage).push_back(std::move(bytes));
}

std::vector<ChartVertex> GeometryReader::flatten(Batches& batches, std::vector<ChartVertex> strokes) {
    std::size_t count = strokes.size();
    for (const auto& batch : batches) count += batch.size();
    if (strokes.size() == count) return strokes;
    std::vector<ChartVertex> output;
    output.reserve(count);
    for (auto& batch : batches) {
        auto vertices = batch.take();
        output.insert(output.end(), vertices.begin(), vertices.end());
    }
    output.insert(output.end(), strokes.begin(), strokes.end());
    return output;
}

// Community contours carry their own labels. Grids also state their reference.
void GeometryReader::contour(const OGRLineString& curve, const ChartRow& feature, const Style& style, double depth) {
    const auto tag = [&](const char* key) {
        const auto* value = featureAttribute(feature.source().sourceAttributes, key);
        return value ? attributeText(*value) : std::string{};
    };
    const auto kind = tag("osea:kind");
    const bool modeled = kind == "modeled";
    OGREnvelope box;
    curve.getEnvelope(&box);
    const auto a = projection_(box.MinX, box.MinY);
    const auto b = projection_(box.MaxX, box.MaxY);
    const double span = std::max(std::abs(a.x - b.x), std::abs(a.y - b.y));
    const int last = curve.getNumPoints() - 1;
    auto limited = style;
    // OpenSeaMap contours are drawn whole. Only grids have tiny loops.
    if (!kind.empty() && !oseaTileEdge(curve.getX(0), curve.getY(0)) &&
        !oseaTileEdge(curve.getX(last), curve.getY(last)) && span < 130.) {
        limited.max_scale = stricter_scale_limit(style.max_scale, oseaContourScale(span));
    }
    line(curve, limited);
    // Every label names its unit, so an isoline is never read as a sounding.
    // A long line also states its reference once. Shorter ones keep it in
    // the feature inspector.
    const std::string reference = std::string(tag("osea:datum") == "MSL" ? " MSL" : "") + (modeled ? " (model)" : "");
    const auto length = curve.get_Length();
    const int anchors = std::clamp(int(span / 2500.), 1, 12);
    const bool selectable = patterns_ && patterns_->runtimeDepthUnits;
    const bool stated = anchors > 1 && !reference.empty();
    // Bare depths wait for the zoom at which the reference fits, and the
    // caption that carries it is placed first.
    const auto scale = oseaContourLabelScale(span, stated ? .018 : .010);
    for (int k = 0; k < anchors; ++k) {
        const int i = (k + anchors / 2) % anchors;
        const bool full = stated && k == 0;
        if (scale <= 0) continue;
        // Distance along the line also works for two-vertex segments and
        // unevenly sampled stretches of coastline.
        OGRPoint anchor;
        curve.Value(length * ((i + .5) / anchors), &anchor);
        const auto position = projection_(anchor.getX(), anchor.getY());
        for (const auto unit : soundingUnits) {
            if (!selectable && unit != SoundingUnit::metres) break;
            const auto label = oseaContourLabel(depth, unit, full ? reference : std::string{});
            const PositionedText text{.label = label, .offset_y = -2., .font_size = 9};
            add_chart_instruction(position, feature, catalogue_text_instruction(text), true,
                stricter_scale_limit(style.max_scale, scale), label, "DEPCNT",
                selectable ? unit : SoundingUnit::any);
        }
    }
}

void GeometryReader::read_geometry(const OGRGeometry& geometry, std::string_view acronym,
                   const ChartRow& feature, const Style& style, bool collect_hazards) {
    switch (wkbFlatten(geometry.getGeometryType())) {
    case wkbPoint:
        point(*geometry.toPoint(), acronym, feature);
        break;
    case wkbLineString:
        if (community_ && acronym == "DEPCNT" && geometry.toLineString()->getNumPoints() >= 2) {
            if (const auto depth = number(feature, "VALDCO")) {
                contour(*geometry.toLineString(), feature, style, *depth);
                break;
            }
        }
        line(*geometry.toLineString(), style);
        if (collect_hazards && underwater_hazard(acronym)) {
            hazard_line(*geometry.toLineString(), acronym, feature);
        }
        if (!style.catalogue_symbols.empty() || !style.catalogue_text.empty() || style.place_name) {
            OGRLineString projected;
            const auto& curve = *geometry.toLineString();
            for (int index = 0; index < curve.getNumPoints(); ++index) {
                const auto coordinate = project(curve, index);
                if (finite(coordinate)) {
                    projected.addPoint(coordinate.x, coordinate.y);
                }
            }
            OGRPoint middle;
            if (projected.getNumPoints() >= 2) {
                const auto length = projected.get_Length();
                projected.Value(length * 0.5, &middle);
                const XY center{middle.getX(), middle.getY()};
                if (style.place_name && style.place_name->consider(center, length) &&
                    (acronym == "FAIRWY" || acronym == "WTWAXS")) {
                    const auto spacing = fairway_label_spacing_mm * metres_per_mm_;
                    const auto sections = fairway_sections(length, spacing);
                    for (int section = 0; sections > 1 && section < sections; ++section) {
                        OGRPoint alternate;
                        projected.Value(length * (section + 0.5) / sections, &alternate);
                        style.place_name->repeat({alternate.getX(), alternate.getY()}, spacing);
                    }
                }
                catalogue_marks(center, feature, style, acronym);
            }
        }
        break;
    case wkbPolygon:
        polygon(*geometry.toPolygon(), acronym, feature, style);
        break;
    case wkbMultiPoint:
    case wkbMultiLineString:
    case wkbMultiPolygon:
    case wkbGeometryCollection:
        for (const auto* part : *geometry.toGeometryCollection()) {
            read_geometry(*part, acronym, feature, style, collect_hazards);
        }
        break;
    default:
        break;
    }
}

void GeometryReader::point(const OGRPoint& geometry, std::string_view acronym, const ChartRow& feature) {
    const auto position = projection_(geometry.getX(), geometry.getY());
    if (!finite(position) || geometry.IsEmpty()) {
        return;
    }
    if (acronym == "SOUNDG") {
        const double depth = geometry.Is3D() ? geometry.getZ()
            : number(feature, "DEPTH").value_or(std::numeric_limits<double>::quiet_NaN());
        if (std::isfinite(depth) && std::abs(depth) <= 100'000) {
            geometry_bounds_.include(position);
            Sounding sounding{.x = static_cast<float>(position.x), .y = static_cast<float>(position.y),
                .depth = static_cast<float>(depth),
                .max_scale = feature_scale_limit(feature), .source_record = source_record_,
                .native_s101 = feature.native(),
                .shoalerThanDepthArea = number(feature, "EXPSOU") == 2};
            if (const auto scale = minimum_scale(feature);
                scale >= 1 && scale < 2'147'483'647 && std::trunc(scale) == scale) {
                sounding.sourceScale = static_cast<std::uint32_t>(scale);
            }
            if (patterns_) {
                sounding.vertical_quality = list_flags(feature, "QUASOU");
                // S-101 has a feature type for what S-57 encodes as a quality.
                if (feature.source().type == "DepthNoBottomFound") sounding.vertical_quality |= 1U << 5;
                sounding.vertical_technique = list_flags(feature, "TECSOU");
                sounding.status = list_flags(feature, "STATUS");
                sounding.horizontal_quality = linked_node_quality(feature, node_qualities_, topology_);
            }
            if (consumer_) consumer_->sounding(sounding);
            else scene_.soundings.push_back(sounding);
        }
        return;
    }
    GeosGeometry shape(nullptr, GeosDeleter{geos_.context});
    if (underwater_hazard(acronym)) {
        shape.reset(GEOSGeom_createPointFromXY_r(geos_.context, position.x, position.y));
    }
    symbol(position, acronym, feature, std::move(shape));
}

EncPoint GeometryReader::feature_point(XY position, std::string_view acronym, const ChartRow& feature) const {
    EncPoint point{static_cast<float>(position.x), static_cast<float>(position.y),
                   std::string(acronym), {}};
    const auto& record = feature.source();
    point.safety_contour = safety_contour_;
    point.native_s101 = feature.native();
    point.source_record = source_record_;
    if (!record.type.starts_with("InlandEncObject:")) point.s101_type = record.type;
    if (point.native_s101) {
        const auto field = [&](std::string_view code) {
            const auto* value = featureAttribute(record.sourceAttributes, code);
            return value ? attributeText(*value) : std::string{};
        };
        if (record.sourceType.starts_with("osea:")) {
            point.attributes.emplace_back("PORTRAYAL_FEATURE_ID", record.sourceId);
            point.attributes.emplace_back("PORTRAYAL_OSEA", "1");
            // A lighthouse can be owned by a lateral or special-purpose
            // beacon. Check the site tags before promoting its support.
            if (record.scaleMinimum >= 5'000'000 &&
                (acronym == "LNDMRK" || acronym == "BUISGL" || acronym.starts_with("BCN"))) {
                const auto type = field("seamark:type");
                if (type == "light_major" || type == "lighthouse" || field("man_made") == "lighthouse" ||
                    field("building") == "lighthouse" || field("seamark:landmark:category") == "lighthouse") {
                    point.attributes.emplace_back("PORTRAYAL_LIGHTHOUSE", "1");
                }
            }
            if ((acronym == "BRIDGE" || acronym == "DAMCON") && feature.primitive() == 1) {
                point.s101_type.clear(); // Use the point landmark conversion for these structures.
            }
            if (record.type == "LightSectored") {
                point.attributes.emplace_back("PORTRAYAL_SECTOR_GROUP",
                    record.sourceId.substr(0, record.sourceId.find('/')));
            }
            // Its records name their one structure themselves.
            const auto isStructure = [](const FeatureLink& link) {
                return link.kind == RecordKind::feature && link.association == "StructureEquipment" &&
                       link.role == "structure" && !link.targetId.empty();
            };
            const auto structure = std::ranges::find_if(record.links, isStructure);
            if (structure != record.links.end() && std::ranges::count_if(record.links, isStructure) == 1) {
                point.attributes.emplace_back("PORTRAYAL_ASSOCIATED_SUPPORT", structure->targetId);
            }
        }
        const auto agency = field("producingAgency");
        const auto id = field("featureIdentificationNumber");
        const auto subdivision = field("featureIdentificationSubdivision");
        if (!agency.empty() && !id.empty() && !subdivision.empty()) {
            point.attributes.emplace_back("PORTRAYAL_FEATURE_ID", agency + ':' + id + ':' + subdivision);
        }
        if (acronym == "LIGHTS" && !number(feature, "VALNMR")) {
            // Sector ranges can be nested in the S-101 complex attribute.
            double nominalRange = 0;
            for (const auto& attribute : record.attributes) {
                if (!attribute.code.starts_with("sectorCharacteristics") ||
                    attribute.code.find(".valueOfNominalRange") == std::string::npos) continue;
                const auto value = attributeText(attribute.value());
                const auto range = numeric_token(value);
                if (range && std::isfinite(*range) && *range > 0 && *range <= 100) {
                    nominalRange = std::max(nominalRange, *range);
                }
            }
            if (nominalRange > 0) point.attributes.emplace_back("PORTRAYAL_NOMINAL_RANGE", std::to_string(nominalRange));
        }
        if (associations_) associations_->attach(point, record);
        point.attributes.emplace_back("PRIM", std::to_string(feature.primitive()));
        point.attributes.emplace_back("LNAM", record.sourceId);
        if (record.scaleMinimum > 0) {
            point.attributes.emplace_back("scaleMinimum", portrayalText(record.scaleMinimum));
        }
        if (associations_) {
            const auto name = displayedName(record.attributes, settings_.language);
            if (!name.empty()) point.attributes.emplace_back("_name", name);
        }
    }
    for (const auto& field : feature.attributes()) {
        std::string_view name = field.code;
        const auto& value = field.value();
        if (std::holds_alternative<std::monostate>(value)) {
            // An explicitly unknown opening clearance is distinct from an unbounded span.
            if (acronym == "BRIDGE" && name == Field{"VERCOP"}.in(point.native_s101)) {
                point.attributes.emplace_back(name, std::string{});
            }
            continue;
        }
        if (point.native_s101) {
            if (name == "scaleMinimum" || feature.hides(name)) continue;
            // An OSEA mark shows one sector and has its own values. With the list
            // of all sectors on each mark, a lighthouse with 18 of them would
            // not fit in the working set of one position.
            if (community_ && name.starts_with("sectorCharacteristics")) continue;
            if (community_ && name == "communicationChannel") {
                // OSEA captions print the radio channels with their count.
                point.attributes.emplace_back(name, portrayalText(value));
            } else {
                append_native(point.attributes, {}, field);
            }
            continue;
        }
        if (record_field(name)) continue;
        // Inland S-57 spells this attribute in lowercase. The shared
        // Bridge rule uses it to select a fixed or opening span.
        if (acronym == "BRIDGE" && name == "catbrg") name = "CATBRG";
        point.attributes.emplace_back(name, portrayalText(value));
    }
    if (settings_.chart_one) {
        point.attributes.emplace_back("PORTRAYAL_METRES_PER_MM", std::to_string(metres_per_mm_));
    }
    if (acronym == "NEWOBJ" && (topology_ || !buoyage_systems_.empty())) {
        const auto* geometry = feature.geometry();
        if (geometry && wkbFlatten(geometry->getGeometryType()) == wkbPoint) {
            const auto system = topology_ ? topology_->buoyageSystem(*geometry->toPoint())
                                          : legacyBuoyageSystem(*geometry);
            if (system == 1 || system == 2) {
                point.attributes.emplace_back("PORTRAYAL_BUOYAGE_SYSTEM", std::to_string(*system));
            }
        }
    }
    if (acronym == "NEWOBJ" && text_field(feature, "CLSNAM") == chartTextClass && !text_field(feature, "CM93_CLASS").empty()) {
        // Show the text at the scales of its chart like the name of a region.
        point.attributes.emplace_back("ENC_PLACE_NAME", text_field(feature, "OBJNAM"));
        point.attributes.emplace_back("ENC_PLACE_CLASS", "LNDRGN");
    }
    if (acronym == "LIGHTS" && !point.native_s101) {
        const auto types = feature.integers("NAME_RCNM");
        const auto ids = feature.integers("NAME_RCID");
        if (types.size() == 1 && ids.size() == 1 && types[0] == 110 && ids[0] > 0) {
            point.attributes.emplace_back("PORTRAYAL_LIGHT_NODE", std::to_string(ids[0]));
        }
    }
    return point;
}

std::optional<int> GeometryReader::legacyBuoyageSystem(const OGRGeometry& geometry) const {
    std::optional<int> system;
    for (const auto& [category, area] : buoyage_systems_) {
        if (!area->Intersects(&geometry)) continue;
        if (system && *system != category) return {};
        system = category;
    }
    return system;
}

void GeometryReader::symbol(XY position, std::string_view acronym, const ChartRow& feature, GeosGeometry shape) {
    geometry_bounds_.include(position);
    auto point = feature_point(position, acronym, feature);
    if (shape) {
        if (consumer_) surrounding_depths_.annotateSpilled(point, shape.get());
        else surrounding_depths_.hazard(std::move(shape), scene_.points.size());
    }
    emitPoint(std::move(point));
}

void GeometryReader::add_chart_instruction(XY position, const ChartRow& feature, std::string instruction,
                           bool catalogue_text , float max_scale ,
                           std::string_view place_name , std::string_view place_class ,
                           SoundingUnit depth_unit , bool display_base ,
                           bool unbounded_base) {
    EncPoint point{static_cast<float>(position.x), static_cast<float>(position.y), "NEWOBJ", {}};
    point.source_record = source_record_;
    point.native_s101 = feature.native();
    point.attributes.emplace_back("SYMINS", std::move(instruction));
    if (catalogue_text) {
        point.attributes.emplace_back("S101_TEXT", "1");
    }
    if (depth_unit != SoundingUnit::any) {
        point.attributes.emplace_back("S101_DEPTH_UNIT", std::to_string(static_cast<unsigned>(depth_unit)));
    }
    if (!place_name.empty()) point.attributes.emplace_back("ENC_PLACE_NAME", place_name);
    if (!place_class.empty()) point.attributes.emplace_back("ENC_PLACE_CLASS", place_class);
    point.attributes.emplace_back("PORTRAYAL_SOURCE_SCALE", std::to_string(minimum_scale(feature)));
    if (community_) {
        point.attributes.emplace_back("PORTRAYAL_OSEA", "1");
        unbounded_base = false;
        // Keep local captions at harbour scale. Named geography already
        // carries a producer scale based on the feature's extent.
        if (catalogue_text && place_name.empty()) max_scale = stricter_scale_limit(max_scale, 22000);
        // Several carriageways and footpaths can share a single crossing.
        // Space only their names. Clearance text and symbols stay independent.
        bool spaceName = place_class == "DEPCNT" || place_class == "BRIDGE" || place_class == "LOKBSN" ||
            place_class == "FAIRWY" || place_class == "LAKARE" || place_class == "DOCARE" ||
            place_class == "HRBARE" || place_class == "HRBBSN" || osea_route_area(place_class);
        // Length alone can promote an entire drainage network. Keep
        // mapped navigation routes eligible at their published scales.
        if (catalogue_text && (place_class == "RIVERS" || place_class == "CANALS" || place_class == "SEAARE")) {
            const auto& tags = feature.source().sourceAttributes;
            const auto tag = [&](const char* key) {
                const auto* v = featureAttribute(tags, key);
                return v ? attributeText(*v) : std::string{};
            };
            const auto access = [&](const char* key) {
                const auto value = tag(key);
                return value == "yes" || value == "designated" || value == "permissive";
            };
            if (!featureAttribute(tags, "seamark:type") && !access("boat") && !access("ship") &&
                !access("motorboat")) {
                if (tag("waterway") == "stream") max_scale = stricter_scale_limit(max_scale, 15000);
                if (place_class == "CANALS" && !featureAttribute(tags, "CEMT"))
                    max_scale = stricter_scale_limit(max_scale, 30000);
                if (place_class == "SEAARE" && tag("natural") == "water" && tag("water").empty())
                    max_scale = stricter_scale_limit(max_scale, 45000);
            }
            spaceName = true;
        }
        if (catalogue_text && spaceName && !place_name.empty()) {
            const float source = stricter_scale_limit(feature_scale_limit(feature), max_scale);
            if (source > 0) {
                geometry_bounds_.include(position);
                // Contour captions space out among equal ones, so depths, units
                // and the reference never displace each other here. Layout
                // resolves the rest.
                waterwayNames_.add(place_name, std::move(point), source);
                return;
            }
        }
    }
    if (max_scale > 0 && !unbounded_base) {
        point.attributes.emplace_back("PORTRAYAL_RULE_SCALE", std::to_string(max_scale));
    }
    if (display_base && !community_) point.attributes.emplace_back("PORTRAYAL_DISPLAY_BASE", "1");
    if (unbounded_base) point.attributes.emplace_back("PORTRAYAL_UNBOUNDED_BASE", "1");
    const auto scamin = unbounded_base ? 0.F : stricter_scale_limit(feature_scale_limit(feature), max_scale);
    if (scamin > 0) {
        add(point, "SCAMIN", std::to_string(scamin));
    }
    geometry_bounds_.include(position);
    emitPoint(std::move(point));
}

void GeometryReader::catalogue_marks(XY center, const ChartRow& feature, const Style& style, std::string_view acronym) {
    for (const auto& mark : style.catalogue_symbols) {
        const auto offset_x = mark.offset_x * metres_per_mm_;
        const auto offset_y = mark.offset_y * metres_per_mm_;
        const auto angle = std::fmod(std::fmod(mark.rotation, 360.0) + 360.0, 360.0);
        add_chart_instruction({center.x + offset_x, center.y + offset_y}, feature,
            "SY(" + std::string(mark.glyph) + ',' + std::to_string(angle) + ')', false, mark.max_scale,
            {}, acronym, mark.depth_unit, mark.display_base, mark.unbounded_base);
    }
    std::string text_block;
    float text_scale{};
    SoundingUnit text_unit{SoundingUnit::any};
    for (const auto& text : style.catalogue_text) {
        const auto instruction = catalogue_text_instruction(text);
        if (instruction.empty()) continue;
        if (!text_block.empty() && (text.max_scale != text_scale || text.depth_unit != text_unit)) {
            add_chart_instruction(center, feature, std::move(text_block), true, text_scale, {}, acronym, text_unit);
            text_block.clear();
        }
        if (!text_block.empty()) text_block += ';';
        text_block += instruction;
        text_scale = text.max_scale;
        text_unit = text.depth_unit;
    }
    if (!text_block.empty()) {
        add_chart_instruction(center, feature, std::move(text_block), true, text_scale, {}, acronym, text_unit);
    }
}

} // namespace native_enc_detail

} // namespace chart
