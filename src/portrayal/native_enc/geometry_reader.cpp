/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "portrayal/osea_water.hpp"
#include "portrayal/native_enc/community.hpp"
#include "portrayal/native_enc/detail.hpp"

#include <utility>

namespace chart {

namespace native_enc_detail {

GeometryReader::GeometryReader(Projection projection, EncCellLayout* layout,
                        const Chart1Patterns* patterns, double metres_per_mm, double line_metres_per_mm,
                        const PortrayalSettings& settings, double safety_contour,
                        const ApproximateEdges& approximate_edges, const NodeQualities& node_qualities,
                        const EncSceneConsumer* consumer ,
                        const std::filesystem::path& workspace , const EncTopology* topology ,
                        std::stop_token stop , AreaGeometryCache* areaGeometry ,
                        EncOrigin origin )
    : projection_(projection), surrounding_depths_(geos_.context), layout_(layout),
      patterns_(patterns), metres_per_mm_(metres_per_mm), line_metres_per_mm_(line_metres_per_mm),
      settings_(settings),
      safety_contour_(safety_contour), approximate_edges_(approximate_edges),
      node_qualities_(node_qualities), consumer_(consumer), topology_(topology), stop_(stop),
      areaGeometry_(areaGeometry), origin_(origin) {
    if (consumer_) {
        areaBufferBytes_ = std::min<std::size_t>(consumer_->vertexBufferBytes / 5, 2ULL << 20);
        remainingBatchBytes_ = consumer_->vertexBufferBytes - areaBufferBytes_;
        area_triangle_file_ = workspace / "area-triangles";
        for (std::size_t i = 0; i < triangles_.size(); ++i) {
            triangles_[i].spillTo(workspace / ("triangle-pass-" + std::to_string(i)), &remainingBatchBytes_);
            lines_[i].spillTo(workspace / ("line-pass-" + std::to_string(i)), &remainingBatchBytes_);
            deferredTriangles_[i].spillTo(workspace / ("hazard-triangle-pass-" + std::to_string(i)), &remainingBatchBytes_);
            deferredLines_[i].spillTo(workspace / ("hazard-line-pass-" + std::to_string(i)), &remainingBatchBytes_);
        }
        strokes_.spillTo(workspace / "strokes", &remainingBatchBytes_);
        deferredStrokes_.spillTo(workspace / "hazard-strokes", &remainingBatchBytes_);
        surrounding_depths_.spillTo(workspace / "depth-areas.sqlite", stop);
    }
}

void GeometryReader::indexDepthAreas(const ChartRow& feature) {
    const auto minimum = number(feature, "DRVAL1");
    const auto* geometry = feature.geometry();
    if (minimum && geometry && !geometry->IsEmpty()) addDepthArea(*geometry, *minimum);
}

void GeometryReader::read_buoyage_systems(OGRLayer& layer) {
    layer.ResetReading();
    for (Feature feature(layer.GetNextFeature(), OGRFeature::DestroyFeature); feature;
         feature.reset(layer.GetNextFeature())) {
        std::unique_ptr<OGRGeometry> area(feature->StealGeometry());
        if (!area || area->IsEmpty() || area->getDimension() != 2) continue;
        const auto system = feature->GetFieldIndex("MARSYS");
        buoyage_systems_.emplace_back(system < 0 ? 0 : feature->GetFieldAsInteger(system), std::move(area));
    }
    layer.ResetReading();
}

void GeometryReader::read(std::string_view acronym, const ChartRow& feature, std::uint32_t source_record) {
    const auto& object = feature.source();
    current_geometry_ = object.geometry;
    areaDigest_.reset();
    polygonComponent_ = 0;
    source_record_ = source_record;
    const auto* geometry = feature.geometry();
    if (!geometry || geometry->IsEmpty()) {
        return;
    }
    const auto primitive = feature.primitive();
    community_ = object.sourceType.starts_with("osea:");
    const auto communityAnchor = [&]() -> std::optional<XY> {
        if (object.sourceType == "osea:boundary") return std::nullopt;
        const auto* field = featureAttribute(object.sourceAttributes, "osea:anchor");
        const auto* anchor = field ? std::get_if<std::vector<std::int64_t>>(field) : nullptr;
        if (!anchor || anchor->size() != 2) return std::nullopt;
        return projection_((*anchor)[0] / 1e7, (*anchor)[1] / 1e7);
    };
    if (community_) {
        // OSEA supplies complementary, hole-preserving surface polygons.
        // Never infer depth, land or a second coastline from facility tags.
        if (object.scaleMinimum == 0 && (acronym == "UNSARE" || acronym == "LNDARE")) {
            const bool land = acronym == "LNDARE";
            // A dedicated palette token lets the fragment shader repeat
            // PRTSUR01 on water triangles only, at every zoom level.
            const auto fill = land ? chart_one_color("LANDA", patterns_) : paletteToken(communityWaterPaletteIndex);
            read_geometry(*geometry, acronym, feature, {.fill = fill, .pass = land ? Pass::land : Pass::water});
            return;
        }
        if (acronym.starts_with("osea:")) {
            community_object(acronym, feature, *geometry, communityAnchor());
            return;
        }
        // OSM may supply only a label point or an axis for a feature
        // whose catalogue rule requires a surface. Keep the owner name
        // without drawing a fictitious area or a missing-symbol mark.
        const bool lockPoint = primitive == 1 && acronym == "LOKBSN";
        // These are names for loosely defined areas, not landmarks.
        // Keep them off the chart until the inner harbour is visible.
        const auto* placeTag = primitive == 1 && acronym == "LNDRGN"
            ? featureAttribute(object.sourceAttributes, "place") : nullptr;
        const auto place = placeTag ? attributeText(*placeTag) : std::string{};
        const auto* regions = feature.value("CATLND");
        const bool cave = primitive == 1 && acronym == "LNDRGN" && regions && osea_cave(portrayalText(*regions));
        const bool localName = !cave && (place == "locality" || place == "neighbourhood" || place == "quarter");
        const bool labelOnly = localName || acronym == "IslandGroup" ||
            (acronym == "LAKARE" && primitive < 3 && object.sourceType != "osea:boundary") ||
            (acronym == "SEAARE" && primitive == 2) ||
            (primitive == 1 && (acronym == "FAIRWY" || osea_route_area(acronym) ||
                                acronym == "RIVERS" || acronym == "CANALS" || acronym == "Tideway" ||
                                acronym == "DOCARE" || (acronym == "RUNWAY" && object.type != "Helipad") ||
                                (acronym == "LNDELV" && !number(feature, "ELEVAT"))));
        if (labelOnly || lockPoint) {
            const auto position = communityAnchor();
            if (!position) return;
            if (lockPoint) {
                add_chart_instruction(*position, feature, "SY(POSGEN04,0)", false, 0, {}, acronym);
            }
            const auto name = feature_name(feature, settings_.language);
            if (!name.empty()) {
                const PositionedText text{.label = name, .offset_y = lockPoint ? -3.51 : 0};
                add_chart_instruction(*position, feature, catalogue_text_instruction(text),
                                      true, localName ? 22000 : 0, name, acronym);
            }
            return;
        }
        if (cave) {
            // The catalogue marks a cave like any other place and leaves an
            // unnamed one without a label. Say what the mark stands for.
            if (const auto position = communityAnchor()) {
                add_chart_instruction(*position, feature, "SY(OSMCAVE,0)", false, 0, {}, acronym);
                const auto label = osea_cave_label(
                    feature_name(feature, settings_.language));
                const PositionedText text{.label = label, .offset_y = -3.51};
                add_chart_instruction(*position, feature, catalogue_text_instruction(text), true, 0, label, acronym);
            }
            return;
        }
        if ((oseaPointEquipment(object.type) && primitive > 1) || (acronym == "CRANES" && primitive == 2)) {
            // Use the point symbol for equipment on a structure or a crane
            // represented by the length of its boom.
            if (const auto position = communityAnchor()) {
                auto mark = feature_point(*position, acronym, feature);
                mark.attributes.emplace(mark.attributes.begin(), "PRIM", "1");
                emitPoint(std::move(mark));
            }
            return;
        }
        if (primitive == 1 && acronym != "SOUNDG" && !featureAttribute(object.sourceAttributes, "osea:anchor") &&
            acronym != "LIGHTS" && acronym != "RTPBCN" && acronym != "RADRFL") return;
    }
    if (!community_ && patterns_ && primitive >= 2 && primitive <= 3 && underwater_hazard(acronym)) {
        // Hazard portrayal needs the deepest surrounding depth over its full geometry.
        // Capture the geometry and anchor now, then style it after the depth index runs.
        const auto first = scene_.points.size();
        bufferPoints_ = true;
        read_geometry(*geometry, acronym, feature, {.surface_symbol = true});
        bufferPoints_ = false;
        const auto end = scene_.points.size();
        if (end != first) {
            deferred_hazards_.push_back({consumer_ ? feature : feature.retained(), first, end, primitive});
        }
        if (consumer_) {
            surrounding_depths_.apply(scene_.points);
            const auto fallbackPoints = scene_.points.size();
            deferredPaint_ = true;
            bufferPoints_ = true;
            paint_deferred_hazards();
            bufferPoints_ = false;
            deferredPaint_ = false;
            for (std::size_t i = 0; i < scene_.points.size(); ++i) {
                auto& point = scene_.points[i];
                if (point.acronym.empty()) continue;
                if (i >= fallbackPoints && consumer_->deferredPoint) consumer_->deferredPoint(std::move(point));
                else consumer_->point(std::move(point));
            }
            scene_.points.clear();
        }
        return;
    }
    auto style = style_for(acronym, feature, patterns_, settings_, safety_contour_);
    if (patterns_ && acronym != "NEWOBJ") {
        style.fill = patterns_->palette.from_day(style.fill);
        style.edge = patterns_->palette.from_day(style.edge);
    }
    CatalogueCommands commands;
    ApproximateBoundary approximate;
    const bool safety_line = !community_ && acronym == "DEPCNT" && number(feature, "VALDCO") == safety_contour_;
    // S-57 Group 1 provides continuous land/water coverage and the
    // safety contour remains available as the view scale changes.
    style.max_scale = safety_line || number(feature, "GRUP") == 1 ? 0 : feature_scale_limit(feature);
    const bool inlandWaterwayLine = acronym == "WTWAXS" || acronym == "WTWPRF";
    OseaBankDensity banks;
    if (community_ && object.sourceType == "osea:boundary") {
        if (acronym == "COALNE" && metres_per_mm_ >= 15 && metres_per_mm_ <= 200) {
            const auto measure = [&](const auto& self, const OGRGeometry& part) -> void {
                if (wkbFlatten(part.getGeometryType()) == wkbLineString) {
                    const auto& curve = *part.toLineString();
                    if (curve.getNumPoints() < 2) return;
                    auto a = project(curve, 0);
                    for (int i = 1; i < curve.getNumPoints(); ++i) {
                        const auto b = project(curve, i);
                        if (finite(a) && finite(b)) banks.add(a, b);
                        a = b;
                    }
                } else if (OGR_GT_IsSubClassOf(part.getGeometryType(), wkbGeometryCollection)) {
                    for (const auto* child : *part.toGeometryCollection()) self(self, *child);
                }
            };
            measure(measure, *geometry);
            style.banks = &banks;
        }
        // A real polygon edge is a stroke, never a new point or curve
        // feature for a surface-only catalogue rule.
        if (acronym == "LNDARE" || acronym == "SEAARE" || acronym == "BUISGL") return;
        if (!style.edge) style.edge = chart_one_color("CHGRD", patterns_);
        if (acronym == "RESARE" || acronym == "TSSBND" || osea_route_area(acronym) ||
            acronym == "MooringArea" || acronym == "ACHARE") {
            style.edge = chart_one_color("CHMGD", patterns_);
            style.dashed = true;
            style.width_mm = 0.24;
        }
        // Practice areas, explosives and dumping grounds keep the dash and
        // color of the catalogue, in the lighter community weight.
        if (acronym == "MIPARE" || acronym == "DMPGRD" || acronym == "CTNARE") {
            style.edge = chart_one_color(acronym == "CTNARE" ? "TRFCD" : "CHMGD", patterns_);
            style.dashed = true;
            style.width_mm = 0.32;
        }
        // Marsh, sand and reeds have no surveyed limit.
        if (acronym == "LNDRGN" || acronym == "VEGATN") {
            style.edge = chart_one_color("LANDF", patterns_);
            style.dashed = true;
            style.width_mm = 0.2;
        }
    } else if (community_ && primitive == 2 && osea_route_area(acronym)) {
        style.edge = chart_one_color("CHMGD", patterns_);
        style.pass = Pass::boundaries;
        style.dashed = acronym == "ISTZNE";
        style.width_mm = 0.24;
    } else if (const auto limit = community_ && primitive == 2 ? osea_limit_stroke(acronym, object.sourceAttributes) : std::nullopt) {
        style.edge = 0;
        style.pass = Pass::boundaries;
        style.catalogue_strokes.push_back(*limit);
    } else if (community_ && acronym == "DEPCNT" &&
               (featureAttribute(object.sourceAttributes, "osea:kind") ||
                number(feature, "VALDCO") == safety_contour_)) {
        // Grid-derived MSL lines remain ordinary contours, even on an
        // exact match with the requested depth. Skip safety styling in Lua.
        style.width_mm = 0.20;
    } else if (community_ && primitive == 2 && acronym == "LOKBSN") {
        // Keep the lock axis without invoking the basin surface rule.
    } else if (community_ && primitive == 2 && (acronym == "CANALS" || acronym == "RIVERS")) {
        // OSM waterway axes run down the middle of the surface polygon.
        // Use a fine dotted line instead of drawing a second bank.
        style.edge = 0;
        style.catalogue_strokes.push_back(simple_stroke("dot,0.20,CHGRD"));
    } else if (community_ && primitive == 2 && acronym == "ROADWY") {
        // A 0.64 mm road at 1:22,000 covers 14 m of waterfront. Draw
        // local street centrelines as thin lines, keeping wider strokes
        // for motorways and major roads only.
        const auto category = number(feature, "CATROD");
        if (category == 1 || category == 2) {
            style.catalogue_strokes.push_back(simple_stroke(
                category == 1 ? "solid,0.28,CHGRD" : "solid,0.20,CHGRD"));
        } else {
            style.edge = chart_one_color("CHGRD", patterns_);
        }
    } else if (community_ && primitive == 2 &&
               (acronym == "FERYRT" || acronym == "RECTRC" || acronym == "NAVLNE" ||
                acronym == "FAIRWY" || acronym == "RESARE" || acronym == "SMCFAC" ||
                acronym == "HRBFAC" || acronym == "MooringArea" || acronym == "ACHARE" || acronym == "AIRARE")) {
        // OSM often has only a centreline, and several ferry variants
        // can share that line. Avoid repeated ship and direction motifs.
        const bool zone = acronym == "RESARE" || acronym == "MooringArea" || acronym == "ACHARE";
        if (acronym == "FERYRT" || acronym == "RECTRC" || acronym == "NAVLNE" || zone) {
            style.edge = chart_one_color(zone ? "CHMGD" : "CHGRD", patterns_);
            style.dashed = true;
            style.width_mm = 0.2;
        } else {
            style.edge = chart_one_color("CHGRD", patterns_);
        }
    } else if (community_ && primitive == 3 &&
               (acronym == "TSSBND" || acronym == "BUISGL" || acronym == "CBLSUB")) {
        // The boundary has its own line record. Plain building footprints
        // need only the simple palette fill.
    } else if (patterns_ && (inlandWaterwayLine || acronym == "HRBBSN")) {
        // Inland ENC 2.4 line and area lookups leave depth fills to their own objects.
        style.catalogue_strokes.push_back(simple_stroke(inlandWaterwayLine ? "dot,0.32,CHGRD" : "dash,0.32,CHGRF"));
    } else if (patterns_ && patterns_->geometry_portrayal && primitive >= 2 && primitive <= 3 &&
               acronym != "NEWOBJ" && acronym != "M_NSYS" && !underwater_hazard(acronym)) {
        auto attributes = feature_point({0, 0}, acronym, feature);
        resolve_catalogue_style(attributes, primitive, commands, style, safety_line);
        if (acronym == "COALNE" || acronym == "DEPCNT") {
            approximate = approximate_boundary(feature, attributes, primitive, safety_line);
            style.approximate_boundary = approximate.strokes.empty() ? nullptr : &approximate;
        }
    }
    std::set<SourceSegment> masked;
    if (feature.native() && topology_) masked = topology_->maskedSegments(feature);
    if (!masked.empty()) style.masked = &masked;
    if (community_ && patterns_ && primitive == 3 && (acronym == "DEPARE" || acronym == "DRGARE")) {
        style.fill = oseaDepthFill(patterns_->palette, style.fill);
    }
    if (patterns_ && safety_line) {
        // The S-101 depth-area rule emits DEPSC on the shared safety edge.
        // For an explicitly encoded contour, the S-57 line supplies that edge.
        if (style.catalogue_strokes.empty()) {
            style.catalogue_strokes.push_back({.color = "DEPSC", .width = 0.64, .dashes = {}, .symbols = {}});
        } else {
            for (auto& stroke : style.catalogue_strokes) {
                stroke.color = "DEPSC";
                stroke.width = 0.64;
                stroke.max_scale = 0;
            }
        }
        style.edge = 0;
    }
    const bool coastalName = community_ && (acronym == "MooringArea" || acronym == "FORSTC" ||
        acronym == "AIRARE" || acronym == "Tideway" || acronym == "RUNWAY" || acronym == "LOKBSN");
    auto name = !settings_.chart_one && primitive >= 2 && primitive <= 3 &&
                              (geographic_name_class(acronym) || coastalName)
        ? feature_name(feature, settings_.language)
        : std::string{};
    if (placed_text(style, feature, acronym, name)) name.clear();
    // PositionedText borrows its label through geometry processing and
    // instruction generation, including any repeated placement anchors.
    const auto berth_name = acronym == "ACHBRT" ? "Nr " + name : std::string{};
    const auto placeText = [&] {
        PositionedText name_text{.label = name, .offset_y = 0};
        bool has_catalogue_style = false;
        std::erase_if(style.catalogue_text, [&](const PositionedText& text) {
            if (text.depth_unit != SoundingUnit::any) return false;
            const auto label = encoded_feature_name(text.label);
            if (label != name && (berth_name.empty() || label != berth_name)) return false;
            if (!has_catalogue_style) {
                name_text = text;
                name_text.label = label == name ? name : berth_name;
                has_catalogue_style = true;
            }
            return true;
        });
        if (!has_catalogue_style && (acronym == "ACHARE" || acronym == "SEAARE")) {
            name_text.font_size = 8;
        }
        return name_text;
    };
    if (community_ && primitive >= 2) {
        // Clipped fragments share one pre-clip anchor. Draw the geometry
        // of every fragment but place the assembly only in its owner.
        if (const auto position = communityAnchor()) {
            if (!name.empty()) {
                // Use the same collision-aware geographic labels as ENC.
                // A shared tile anchor produces one label at a seam.
                const auto text = placeText();
                add_chart_instruction(*position, feature, catalogue_text_instruction(text),
                                      true, text.max_scale, name, acronym);
            }
            // Contours place their own depth captions along the line.
            if (acronym != "DEPCNT") catalogue_marks(*position, feature, style, acronym);
            if (style.surface_symbol || underwater_hazard(acronym)) {
                symbol(*position, acronym, feature, GeosGeometry(nullptr, GeosDeleter{geos_.context}));
            }
        }
        style.catalogue_symbols.clear();
        style.catalogue_text.clear();
        style.surface_symbol = false;
        if (primitive == 3) {
            style.edge = 0;
            style.complex_line = {};
            style.catalogue_strokes.clear();
            // Named lakes, rivers and basins overlay the authoritative
            // OSEA surface. A shallow-water fill here masks PRTSUR01
            // and suggests a depth the community data does not supply.
            if (acronym == "LNDARE" || acronym == "LAKARE" || acronym == "RIVERS" ||
                acronym == "CANALS" || acronym == "DOCARE" || acronym == "LOKBSN") {
                style.fill = 0;
                style.pattern_fill = {};
                style.catalogue_fills.clear();
            }
        }
        read_geometry(*geometry, acronym, feature, style, false);
        return;
    }
    if (name.empty()) {
        read_geometry(*geometry, acronym, feature, style);
        return;
    }

    PlaceName placement;
    style.place_name = &placement;
    const auto name_text = placeText();
    read_geometry(*geometry, acronym, feature, style);
    if (placement.anchor) {
        const auto instruction = catalogue_text_instruction(name_text);
        add_chart_instruction(*placement.anchor, feature, instruction, true, name_text.max_scale, name, acronym);
        for (const auto anchor : placement.repeats) {
            add_chart_instruction(anchor, feature, instruction, true, name_text.max_scale, name, acronym);
        }
    }
}

void GeometryReader::community_object(std::string_view type, const ChartRow& feature, const OGRGeometry& geometry,
                                      std::optional<XY> position) {
    const auto& object = feature.source();
    const auto mark = communityMark(type, object);
    if (position) {
        // Millimetres. Text that touches the frame of a mark would be dropped.
        constexpr double pitch = 4.8, below = -5.6, line = -4.6;
        const bool component = featureAttribute(object.sourceAttributes, "osea:component");
        const bool marked = !mark.symbols.empty() && (!component || mark.onStructure);
        if (marked) {
            double x = component && mark.beside ? pitch : -pitch / 2 * static_cast<double>(mark.symbols.size() - 1);
            std::string symbols;
            for (const auto symbol : mark.symbols) {
                symbols += "SY(" + std::string(symbol) + ",0," + std::to_string(x) + ",0);";
                x += pitch;
            }
            symbols.pop_back();
            add_chart_instruction(*position, feature, std::move(symbols), false, 0, {}, type);
        }
        PositionedText text{.offset_x = component && mark.beside ? pitch : 0, .offset_y = marked ? below : 0};
        std::string rows;
        if (const auto name = feature_name(feature, settings_.language); !name.empty()) {
            text.label = name;
            rows = catalogue_text_instruction(text);
            text.offset_y += line;
            // Names of places keep the producer's scale, like those of other
            // geography. The name of a shop or a mooring is a harbour detail.
            if (mark.geographic) add_chart_instruction(*position, feature, std::exchange(rows, {}), true, 0, name, type);
        }
        if (!mark.caption.empty()) {
            text.label = mark.caption;
            rows += (rows.empty() ? "" : ";") + catalogue_text_instruction(text);
        }
        // Rows of one instruction stay together when labels are thinned out.
        if (!rows.empty()) add_chart_instruction(*position, feature, std::move(rows), true, 0, {}, type);
    }
    Style style{.pass = Pass::boundaries, .max_scale = feature_scale_limit(feature)};
    switch (feature.primitive()) {
    case 2: // A line, or the mapped edge of an area without the seams of its tiles
        if (mark.stroke.empty()) return;
        style.catalogue_strokes.push_back(simple_stroke(mark.stroke));
        break;
    case 3:
        if (mark.fill.empty()) return;
        style.pass = Pass::land;
        style.fill = (chart_one_color(mark.fill, patterns_) & 0x00ff'ffffU) |
            (static_cast<Color>(std::lround(255.0F * mark.opacity)) << 24U);
        break;
    default:
        return;
    }
    read_geometry(geometry, type, feature, style, false);
}

bool GeometryReader::placed_text(Style& style, const ChartRow& feature, std::string_view acronym, std::string_view name) {
    bool named = false;
    std::erase_if(style.catalogue_text, [&](const PositionedText& text) {
        if (!text.anchor) return false;
        const bool matches = !name.empty() && encoded_feature_name(text.label) == name;
        add_chart_instruction(*text.anchor, feature, catalogue_text_instruction(text), true, text.max_scale,
                              matches ? name : std::string_view{}, acronym, text.depth_unit);
        named |= matches;
        return true;
    });
    return named;
}

void GeometryReader::add_safety_boundary(const OGRLineString& source, bool dashed) {
    source_record_ = 0; // Derived from the boundary of several depth areas.
    auto stroke = simple_stroke(dashed ? "dash,0.64,DEPSC" : "solid,0.64,DEPSC");
    line_stroke(source, stroke, 0);
}

void GeometryReader::inspect(std::string_view source_cell, std::string_view acronym, const ChartRow& feature,
             bool include_extent) {
    const auto* geometry = feature.geometry();
    if (!geometry || geometry->IsEmpty()) {
        return;
    }
    std::unique_ptr<OGRGeometry> projected(geometry->clone());
    if (!projected) {
        return;
    }
    ProjectFeature visitor(projection_);
    projected->accept(&visitor);
    if (!visitor.valid) {
        return;
    }
    OGREnvelope envelope;
    projected->getEnvelope(&envelope);
    if (include_extent) {
        geometry_bounds_.include({envelope.MinX, envelope.MinY});
        geometry_bounds_.include({envelope.MaxX, envelope.MaxY});
    }
    FeatureInfo info;
    info.bounds = {static_cast<float>(envelope.MinX), static_cast<float>(envelope.MinY),
                   static_cast<float>(envelope.MaxX), static_cast<float>(envelope.MaxY)};
    info.max_scale = feature_scale_limit(feature);
    info.dimension = static_cast<std::uint8_t>(std::clamp(projected->getDimension(), 0, 2));
    info.acronym = acronym;
    info.source_cell = source_cell;
    info.name = text_field(feature, "OBJNAM");
    constexpr std::size_t attribute_limit = 32 * 1024;
    for (const auto& field : feature.attributes()) {
        const std::string_view name = field.code;
        if (name == "PRIM" || record_field(name)) continue;
        const auto value = portrayalText(field.value());
        if (!value.empty() && value.size() + info.attributes.size() + 128 <= attribute_limit) {
            info.attributes += feature_attribute(name, value);
            info.attributes += '\n';
        }
    }
    info.geometry.resize(projected->WkbSize());
    if (projected->exportToWkb(wkbNDR, info.geometry.data()) == OGRERR_NONE) {
        scene_.features.push_back(std::move(info));
    }
}

void GeometryReader::include_coverage(const OGRGeometry& geometry, int category) {
    switch (wkbFlatten(geometry.getGeometryType())) {
    case wkbPolygon: {
        const auto& polygon = *geometry.toPolygon();
        if (category == 1) {
            const auto* ring = polygon.getExteriorRing();
            for (int i = 0; ring && i < ring->getNumPoints(); ++i) {
                const auto point = project(*ring, i);
                if (finite(point)) {
                    coverage_.include(point);
                }
            }
        }
        if ((layout_ || (consumer_ && consumer_->coverage)) && (category == 1 || category == 2)) {
            record_coverage(polygon, category == 1);
        }
        break;
    }
    case wkbMultiPolygon:
    case wkbGeometryCollection:
        for (const auto* part : *geometry.toGeometryCollection()) {
            include_coverage(*part, category);
        }
        break;
    default:
        break;
    }
}

EncScene GeometryReader::finish(std::stop_token stop) && {
    std::move(waterwayNames_).finish([&](EncPoint point, float scale) {
        checkPortrayalStop(stop);
        point.attributes.emplace_back("PORTRAYAL_RULE_SCALE", std::to_string(scale));
        add(point, "SCAMIN", std::to_string(scale));
        emitPoint(std::move(point));
    });
    if (!consumer_) {
        // Depth areas and hazard shapes are no longer needed once the
        // catalogue's surrounding-depth attributes have been derived.
        auto depths = std::move(surrounding_depths_);
        depths.apply(scene_.points);
    }
    if (!consumer_) paint_deferred_hazards();
    if (geometry_bounds_.empty()) {
        throw NoDrawableGeometry();
    }
    scene_.bounds = coverage_.empty() ? geometry_bounds_.frame() : coverage_.frame();
    if (layout_) {
        layout_->geometry_bounds = geometry_bounds_.frame();
    }
    if (consumer_) {
        checkPortrayalStop(stop);
        for (std::size_t i = 0; i < triangles_.size(); ++i) {
            triangles_[i].replay(consumer_->triangles, stop);
            deferredTriangles_[i].replay(consumer_->triangles, stop);
        }
        static_assert(AreaGeometryCache::chunkVertices % 6 == 0);
        const auto& strokeSink = consumer_->strokes ? consumer_->strokes : consumer_->triangles;
        strokes_.replay(strokeSink, stop);
        deferredStrokes_.replay(strokeSink, stop);
        if (consumer_->beginLines) {
            checkPortrayalStop(stop);
            consumer_->beginLines();
            checkPortrayalStop(stop);
        }
        for (std::size_t i = 0; i < lines_.size(); ++i) {
            lines_[i].replay(consumer_->lines, stop);
            deferredLines_[i].replay(consumer_->lines, stop);
        }
        checkPortrayalStop(stop);
    } else {
        scene_.triangles = flatten(triangles_, strokes_.take());
        scene_.lines = flatten(lines_);
    }
    if (patterns_) {
        std::clog << "S-101 geometry portrayal used " << catalogue_geometries_ << " catalogue rules, "
                  << fallback_geometries_ << " fallback geometries";
        if (!fallback_classes_.empty()) {
            std::vector<std::string> classes(fallback_classes_.begin(), fallback_classes_.end());
            std::ranges::sort(classes);
            std::clog << " (";
            for (std::size_t index = 0; index < classes.size(); ++index) {
                std::clog << (index == 0 ? "" : ", ") << classes[index];
            }
            std::clog << ')';
        }
        std::clog << '\n';
    }
    if (rejected_polygons_ != 0) {
        std::clog << "Skipped fill for " << rejected_polygons_
                  << " S-57 area(s) GEOS could not triangulate\n";
    }
    return std::move(scene_);
}

} // namespace native_enc_detail

} // namespace chart
