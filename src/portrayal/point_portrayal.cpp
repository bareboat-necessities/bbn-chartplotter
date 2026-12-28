/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "portrayal/points/detail.hpp"
#include "portrayal/buoy_number.hpp"

namespace chart {

namespace point_detail {

PointNames point_names(std::span<const EncPoint> points) {
    PointNames names;
    std::map<std::pair<std::uint64_t, std::string_view>, const EncPoint*> colocated_names;
    constexpr std::array geographic{
        "ACHARE"sv, "ACHBRT"sv, "BERTHS"sv, "BRIDGE"sv, "BUAARE"sv, "LNDARE"sv, "LNDRGN"sv, "SEAARE"sv,
    };
    const auto visibility = [](const EncPoint& point) {
        const auto scale = number<float>(get(point, "SCAMIN")).value_or(0.0F);
        return std::pair(scale > 0.0F ? scale : std::numeric_limits<float>::infinity(),
                         point.acronym != "LIGHTS");
    };
    for (const auto& point : points) {
        if (point.motif || number<int>(get(point, "PRIM")).value_or(1) != 1) continue;
        const auto area_name = get(point, "ENC_PLACE_NAME");
        const bool light = point.acronym == "LIGHTS";
        const bool landmark = point.acronym == "LNDMRK";
        const bool buoy = point.acronym.starts_with("BOY");
        const bool beacon = point.acronym.starts_with("BCN");
        bool light_building = false;
        if (point.acronym == "BUISGL") {
            // S-57 FUNCTN=33 identifies a building that serves as a light structure.
            const auto functions = integer_list(get(point, "FUNCTN"));
            light_building = std::ranges::find(functions, 33) != functions.end();
        }
        const bool light_site = light || landmark || beacon || light_building;
        const bool coastalName = community_mark(point) &&
            (point.acronym == "FORSTC" || point.acronym == "AIRARE" || point.acronym == "LNDELV" ||
             point.acronym == "MooringArea" || point.acronym == "RESARE");
        if (area_name.empty() && !buoy && !light_site && !coastalName &&
            std::ranges::find(geographic, point.acronym) == geographic.end()) {
            continue;
        }
        const bool native = native_mark(point);
        auto name = !area_name.empty() ? std::string(area_name) :
            native ? encoded_feature_name(get(point, "_name")) :
                     encoded_feature_name(get(point, "OBJNAM"), get(point, "NOBJNM"));
        if (buoy && buoyNumber(name).empty()) continue;
        if (name.empty()) continue;
        const auto item = names.emplace(&point, PointName{std::move(name)}).first;
        // Coincident named records may describe the same navigation aid or area.
        // Keep the widest encoded visibility, preferring a structure to its light on a tie.
        const auto [other, inserted] = colocated_names.try_emplace(
            std::pair(position_key(point), std::string_view{item->second.text}), &point);
        if (inserted) continue;
        if (visibility(point) > visibility(*other->second)) {
            names.at(other->second).visible = false;
            other->second = &point;
        } else {
            item->second.visible = false;
        }
    }
    // Match a co-located light by its full name before shortening the buoy caption.
    colocated_names.clear();
    for (auto& [point, caption] : names) {
        if (point->acronym.starts_with("BOY")) caption.text = std::string(buoyNumber(caption.text));
    }
    return names;
}

} // namespace point_detail

ChartOnePlacement placeChartOneLabel(const ChartOneLabel& source, float compilationScale,
                                    const std::function<bool(ChartBounds)>& overlaps) {
    LabelFootprint label{};
    label.pixels = source.pixels;
    label.x = static_cast<float>(source.anchor.x);
    label.y = static_cast<float>(source.anchor.y);
    label.world_units_per_pixel = source.worldUnitsPerPixel;
    label.max_scale = std::max(compilationScale, 1000.0F);
    label.movable = source.movable;
    label.light.flare = source.lightFlare;
    if (source.lightRayEnd) label.light.ray_end = PlanePoint{source.lightRayEnd->x, source.lightRayEnd->y};
    const auto shift = shiftChartOneLabel(label, [&] { return overlaps(label_bounds(label, label.max_scale)); });
    return {label_bounds(label, label.max_scale), shift};
}

MappingStats portray(EncScene& scene, const PortrayalAtlas& atlas,
                     std::vector<SymbolInstance>& symbols, const PortrayalSettings& settings, bool chart1,
                     bool runtimeLayers, std::vector<std::uint64_t>* triangleSources,
                     TopmarkResolution topmarkResolution, const ChartOneLabelOutput* chartOneLabels) {
    const auto lease = RulesPool::acquire(prepared_for(atlas), settings);
    auto& rules = *lease;
    SymbolOutput output{atlas, {}, {}, {}};
    const bool visibility_layout = runtimeLayers && !chart1;
    std::optional<TopmarkAssociations> topmarks;
    if (topmarkResolution == TopmarkResolution::resolveInScene) topmarks.emplace(scene.points);
    const auto light_sectors = sector_groups(scene.points);
    const auto names = chart1 ? PointNames{} : point_names(scene.points);
    const auto emit_name = [&](const EncPoint& point, float max_scale, PointNames::const_iterator named_point) {
        if (named_point == names.end() || !named_point->second.visible) return false;
        const auto first = output.layers[text_layer].size();
        Chart1PointInstruction command{};
        command.text = named_point->second.text;
        command.offset_x_mm = 3.51F;
        command.offset_y_mm = 3.51F;
        command.horizontal_justification = 3;
        command.vertical_justification = 2;
        const auto primary = output.visibility;
        if (visibility_layout) output.visibility = annotationVisibility(primary, false, true);
        const bool drawn = label(output, point, command, max_scale);
        output.visibility = primary;
        output.label_footprint(text_layer, first, feature_name_order(point.acronym), -24.0F, true);
        return drawn;
    };
    std::unordered_map<std::uint64_t, LightLocation> light_locations;
    std::unordered_map<std::string_view, const EncPoint*> structures;
    for (const auto& point : scene.points) {
        if (point.acronym == "LIGHTS") {
            light_locations[position_key(point)].add(point);
        }
        if (visibility_layout && !point.motif && (buoy_or_beacon(point) || point.acronym == "LNDMRK" ||
            point.acronym == "BUISGL" || point.acronym == "LITVES" || point.acronym == "LIGHTS")) {
            const auto source = get(point, "LNAM");
            if (!source.empty()) structures.try_emplace(source, &point);
        }
    }
    const auto support = [&](const EncPoint& point) -> const EncPoint* {
        const auto found = structures.find(get(point, "PORTRAYAL_ASSOCIATED_SUPPORT"));
        return found != structures.end() && position_key(point) == position_key(*found->second) ? found->second : nullptr;
    };
    std::unordered_map<const EncPoint*, SemanticLimit> lightPromotions;
    if (!structures.empty() && !scene.inland) {
        for (const auto& point : scene.points) {
            if (point.acronym != "LIGHTS") continue;
            const auto* structure = support(point);
            if (!structure || (structure->acronym != "LNDMRK" && structure->acronym != "BUISGL" &&
                structure->acronym != "LITVES")) continue;
            auto limit = classify(point, scene.usage_band, scene.inland);
            if (limit.type != VisibilityClass::landfall && limit.type != VisibilityClass::offshoreAid) continue;
            if (hasCategory(point, "CATLIT", {10})) continue; // Subsidiary light.
            if (nominalRange(point) >= 20 &&
                number<int>(get(point, "LITCHR")).value_or(0) != 12) limit = {VisibilityClass::landfall, 500, 32};
            const auto [other, inserted] = lightPromotions.try_emplace(structure, limit);
            if (!inserted && other->second.metresPerPixel < limit.metresPerPixel) other->second = limit;
        }
    }

    for (const auto& sounding : scene.soundings) {
        output.source_record = sounding.source_record;
        output.sourceOrder = sounding.sourceOrder;
        const auto legacyScale = std::isfinite(sounding.max_scale) && sounding.max_scale >= 1 &&
            sounding.max_scale < static_cast<float>(catalogueScaleInfinity)
            ? static_cast<std::uint32_t>(sounding.max_scale) : 0U;
        const auto scale = sounding.sourceScale > 0 ? sounding.sourceScale : legacyScale;
        const SemanticLimit soundingLimit{VisibilityClass::sounding, scene.inland ? 20.F : 100.F, 8};
        if (visibility_layout) {
            output.visibility = {
                .feature = stableIdentity({}, "SOUNDG", sounding.x, sounding.y, sounding.source_record),
                .sourceScale = scale, .fallbackMpp = soundingLimit.metresPerPixel,
                .compilationMpp = compilationLimit(scene.compilation_scale, soundingLimit, scene.inland),
                .category = VisibilityClass::sounding,
                .source = scale == 0 ? ScaleSource::none : (sounding.native_s101 ? ScaleSource::s101 : ScaleSource::s57),
                .isolatedSounding = sounding.shoalerThanDepthArea,
            };
        }
        for (const auto unit : soundingUnits) {
            if (unit != SoundingUnit::metres && !runtimeLayers) break;
            auto& layer = output.layers[sounding_layer];
            const auto first = layer.size();
            rules.sounding(sounding, unit, [&](auto symbol, float offset) {
                if (output.emit(symbol, sounding.x, sounding.y,
                                {.priority = sounding_layer, .x = offset, .max_scale = sounding.max_scale,
                                 .world_units_per_pixel = sounding.world_units_per_pixel})) {
                    layer.back().layer = ChartLayer::soundings;
                    layer.back().soundingUnit = unit;
                    layer.back().sounding_depth = sounding.depth;
                }
            });
            if (!chart1 || unit == SoundingUnit::metres) {
                output.label_footprint(sounding_layer, first, LabelOrder::sounding, sounding.depth, false);
            }
            if (unit == SoundingUnit::metres && first < layer.size()) ++output.stats.sounding_labels;
        }
    }

    std::unordered_set<std::string> diagnostic_rules;
    struct SignalCaption {
        const EncPoint* point;
        float max_scale;
        std::string text;
    };
    std::vector<SignalCaption> paper_signals;
    const auto trackTriangles = [&] {
        if (triangleSources) triangleSources->resize(scene.triangles.size() / 3, output.sourceOrder);
    };
    for (const auto& point : scene.points) {
        trackTriangles();
        output.source_record = point.source_record;
        output.sourceOrder = point.sourceOrder;
        output.visibility = {};
        rules.set_safety_contour(point.safety_contour >= 0 ? point.safety_contour : settings.safety_contour);
        if (point.motif) {
            output.emit_motif(point, visibility_layout);
            continue;
        }
        if (visibility_layout) {
            output.visibility = pointVisibility(point, scene.compilation_scale, scene.usage_band, scene.inland);
            if (const auto* structure = support(point)) output.visibility.parent = pointIdentity(*structure);
            const auto promotion = lightPromotions.find(&point);
            const auto equipment = support(point);
            const auto linkedPromotion = equipment ? lightPromotions.find(equipment) : lightPromotions.end();
            const bool wideLight = point.acronym == "LIGHTS" && !hasCategory(point, "CATLIT", {10}) &&
                nominalRange(point) >= 20 &&
                number<int>(get(point, "LITCHR")).value_or(0) != 12 &&
                output.visibility.category == VisibilityClass::offshoreAid;
            const auto rank = promotion != lightPromotions.end() ? promotion :
                (wideLight ? linkedPromotion : lightPromotions.end());
            if (rank != lightPromotions.end() && rank->second.metresPerPixel > output.visibility.fallbackMpp) {
                output.visibility.category = rank->second.type;
                output.visibility.fallbackMpp = rank->second.metresPerPixel;
                output.visibility.compilationMpp = compilationLimit(scene.compilation_scale, rank->second, scene.inland);
            }
        }
        const auto max_scale = visibility_layout ? drawingScale(output.visibility) :
            std::max(0.0F, number<float>(get(point, "SCAMIN")).value_or(0));
        const auto named_point = names.find(&point);
        if (point.acronym == "NEWOBJ") {
            if (named_point != names.end() && !named_point->second.visible) continue;
            chart1_symbols(output, rules, point, max_scale, chart1, scene.inland);
            continue;
        }
        if (point.acronym == "NOTMRK") {
            // Paint prohibitions above other co-located notices.
            constexpr std::pair<std::string_view, int> notices[]{
                {"NOTMRK01", 12},                         // Prohibition
                {"NOTMRK02", 11}, {"NOTMRK02", 11},       // Regulation and restriction
                {"NOTMRK03", 10}, {"NOTMRK03", 10},       // Recommendation and information
            };
            const auto function = number<unsigned>(get(point, "fnctnm")).value_or(0);
            if (function < 1 || function > std::size(notices)) {
                ++output.stats.unsupported_points;
                continue;
            }
            const auto [symbol, priority] = notices[function - 1];
            if (output.emit(symbol, point.x, point.y, {.priority = priority, .max_scale = max_scale,
                            .world_units_per_pixel = point.world_units_per_pixel})) {
                if (point.world_units_per_pixel <= 0) {
                    output.mark(static_cast<std::size_t>(priority), ++output.next_group, LayoutKind::aid);
                }
                ++output.stats.mapped_points;
            }
            continue;
        }
        if (point.acronym == "T_HMON") {
            // S-101 leaves harmonic tide data to other products. Keep the S-52
            // Chart 1 station depiction using its same-named catalogue SVG.
            output.stats.mapped_points += output.emit("TIDEHT01", point.x, point.y,
                {.priority = 4, .max_scale = max_scale, .world_units_per_pixel = point.world_units_per_pixel});
            continue;
        }
        const auto* rule = feature_code(point);
        if (!rule) {
            output.stats.mapped_points += emit_name(point, max_scale, named_point);
            ++output.stats.unsupported_points;
            continue;
        }
        if ((topmarks ? topmarks->attached(point) : point.attachedTopmark) ||
            (visibility_layout && point.acronym == "TOPMAR")) {
            continue;
        }
        const auto* attachedTopmark = topmarks ? topmarks->mark(point) : nullptr;
        auto topmark = point.resolvedTopmark;
        const bool community = community_mark(point);
        if (!topmark && community && (point.acronym.starts_with("BOY") || point.acronym.starts_with("BCN"))) {
            topmark = number<int>(get(point, topmarkShape));
        }
        if (attachedTopmark) topmark.emplace(number<int>(get(*attachedTopmark, "TOPSHP")).value_or(0));
        const auto topmarkRecord = attachedTopmark ? attachedTopmark->source_record :
            point.resolvedTopmarkRecord ? point.resolvedTopmarkRecord : point.source_record;
        const auto topmarkScale = attachedTopmark ? visibilityDenominator(get(*attachedTopmark, "SCAMIN")) :
            point.resolvedTopmark ? point.resolvedTopmarkScale : output.visibility.sourceScale;
        const auto topmarkIdentity = attachedTopmark ? pointIdentity(*attachedTopmark) :
            stableIdentity({}, "TOPMAR", point.x, point.y, topmarkRecord);
        const bool light = point.acronym == "LIGHTS";
        std::span<const EncPoint* const> additional_sectors;
        if (light) {
            const auto group = light_sectors.find(sector_key(point));
            // Interactive picking needs each arc or ray to retain its source
            // record. PDF export can group linked sectors into one caption.
            if (group != light_sectors.end() &&
                (!runtimeLayers || std::ranges::none_of(group->second, [](const auto* sector) {
                    return sector->source_record != 0;
                })) &&
                std::ranges::find(group->second, &point) != group->second.end()) {
                if (group->second.front() != &point) {
                    emit_name(point, max_scale, named_point);
                    continue;
                }
                additional_sectors = std::span(group->second).subspan(1);
            }
        }
        auto* location = light ? &light_locations.at(position_key(point)) : nullptr;
        const auto* colocated_light = location ? location->neighbor(point) : nullptr;
        const auto firstRun = scene.pointRuns.size();
        PointGeometry geometry(point, atlas, scene, light, visibility_layout);
        std::optional<ChartBounds> directional_flare;
        // Community SCAMIN applies to the complete assembly, including
        // components for which an official display-base rule is unbounded.
        Placement placement{.max_scale = max_scale, .world_units_per_pixel = point.world_units_per_pixel,
                            .enforceSourceScale = community};
        bool symbol_drawn = false;
        bool primary_drawn = false;
        std::optional<VisibilityController> lightController;
        bool label_drawn = false;
        bool name_drawn = false;
        std::string signal_caption;
        if (settings.paper_annotations) {
            if (point.acronym == "FOGSIG") signal_caption = paper_fog_caption(point);
            if (point.acronym == "RTPBCN") signal_caption = paper_racon_caption(point);
        }
        const auto mark_group = ++output.next_group;
        const auto topmark_group = visibility_layout && topmark ? ++output.next_group : mark_group;
        const auto primary = output.visibility;
        const auto mark_kind = markKind(primary.category);
        const auto hazard_rank = visibility_layout ? hazardRank(point) : std::nullopt;
        const bool depthVariants = runtimeLayers;
        auto unit = depthVariants ? SoundingUnit::metres : SoundingUnit::any;
        const auto alternateUnit = [&] { return unit != SoundingUnit::any && unit != SoundingUnit::metres; };
        const auto emit = [&](std::string_view list) {
            instructions(list, placement, max_scale, [&](auto symbol, auto options) {
                const bool summit = community && point.acronym == "LNDELV" && symbol == "POSGEN04";
                if (summit) symbol = "OSMPEAK";
                const bool depth = isDepthPortrayalSymbol(symbol);
                if (alternateUnit() && !depth) return;
                if (community && (symbol == "INFORM01" || symbol == "CHINFO07")) {
                    options.rule_scale = options.rule_scale ? std::min(7999u, options.rule_scale) : 7999;
                }
                const bool attached = topmark && symbol.starts_with("TOPMAR");
                if (attached) {
                    output.source_record = topmarkRecord;
                }
                if (visibility_layout) {
                    output.visibility = instructionVisibility(primary, options);
                    if (attached) {
                        output.visibility.feature = topmarkIdentity;
                        output.visibility.parent = primary.feature;
                        output.visibility.sourceScale = topmarkScale;
                        output.visibility.source = topmarkScale == 0 ? ScaleSource::none :
                            (point.native_s101 ? ScaleSource::s101 : ScaleSource::s57);
                    }
                    options.max_scale = drawingScale(output.visibility);
                }
                const bool drawn = output.emit(symbol, point.x, point.y, options);
                if (drawn && visibility_layout && light && !alternateUnit() && symbol != "INFORM01" && !lightController) {
                    lightController = VisibilityController{{point.x, point.y}, output.visibility};
                }
                output.visibility = primary;
                output.source_record = point.source_record;
                if (drawn && depth) output.layers[options.priority].back().soundingUnit = unit;
                if (drawn && hazard_rank && !attached) {
                    output.layers[options.priority].back().layout_rank = *hazard_rank;
                }
                if (drawn && summit) {
                    // Prefer the higher peak when two compete for the same screen space.
                    output.layers[options.priority].back().layout_rank =
                        -number<float>(get(point, "ELEVAT")).value_or(0);
                }
                if (drawn && (visibility_layout || point.world_units_per_pixel <= 0)) {
                    output.mark(static_cast<std::size_t>(options.priority), attached ? topmark_group : mark_group, mark_kind);
                }
                primary_drawn |= drawn && symbol != "INFORM01";
                symbol_drawn |= drawn;
                if (chart1 && drawn && geometry.geographic_ray_end() &&
                    (symbol.starts_with("LIGHTS") || symbol == "LITDEF11")) {
                    directional_flare = rotated_symbol_bounds(output.layers[options.priority].back());
                }
            }, [&](auto operation, auto argument) {
                if (!alternateUnit()) {
                    const auto visibility = instructionVisibility(primary, placement);
                    symbol_drawn |= geometry.instruction(operation, argument,
                        visibility_layout ? drawingScale(visibility) : placement.max_scale, visibility);
                }
            });
        };
        const auto text = [&](std::string_view content, int priority, bool light_description, bool depth) {
            if (alternateUnit() && !depth) return;
            if (!signal_caption.empty() && point.acronym == "FOGSIG" && content == "(man)") return;
            std::string rendered_name;
            bool feature_name = false;
            if (!depth && !light_description && named_point != names.end()) {
                rendered_name = encoded_feature_name(content);
                const auto& name = named_point->second.text;
                const bool berth = point.acronym == "ACHBRT" || point.acronym == "BERTHS";
                const auto prefix = berth ? "Nr "sv : point.acronym.starts_with("BCN") ? "bn "sv : ""sv;
                feature_name = rendered_name == name ||
                    (point.acronym.starts_with("BOY") && buoyNumber(rendered_name) == name) ||
                    (!prefix.empty() && rendered_name.starts_with(prefix) &&
                     std::string_view(rendered_name).substr(prefix.size()) == name);
                if (feature_name && point.acronym.starts_with("BOY")) rendered_name = name;
                if (feature_name && (!named_point->second.visible || name_drawn)) return;
            }
            const auto first = output.layers[text_layer].size();
            Chart1PointInstruction command{};
            command.text = feature_name ? std::string_view(rendered_name) : content;
            command.offset_x_mm = placement.x;
            auto vertical_offset = placement.text_vertical_offset;
            if (light_description && !chart1 && vertical_offset != 0.0F) {
                // Preserve the catalogue's row order with enough room for our
                // font atlas and the geographic label collision padding.
                const auto& font = chart1_font_metrics();
                const float text_height = (font.ascent_mm + font.descent_mm) *
                                          placement.font_mm / chart1_reference_text_mm;
                const float row_height = text_height + 2.0F * label_gap / portrayal_pixels_per_mm;
                vertical_offset *= std::max(1.0F, row_height / chart1_reference_text_mm);
            }
            command.offset_y_mm = placement.y + vertical_offset;
            command.horizontal_justification = placement.text_horizontal;
            // A long spot height centred on the catalogue offset can cover
            // the elevation marker itself. Start the value beside the mark.
            if (community && point.acronym == "LNDELV" && !feature_name) command.horizontal_justification = 3;
            command.vertical_justification = placement.text_vertical;
            command.text_body_mm = placement.font_mm;
            command.magenta = placement.magenta_text;
            const bool inland_chainage = scene.inland && point.acronym == "DISMAR";
            const auto order = feature_name ? feature_name_order(point.acronym) :
                               light || inland_chainage ? LabelOrder::navigation : LabelOrder::other;
            if (visibility_layout) {
                output.visibility = annotationVisibility(instructionVisibility(primary, placement), light_description,
                                                          feature_name);
            }
            const auto labelScale = visibility_layout ? drawingScale(output.visibility) :
                (feature_name ? max_scale : placement.max_scale);
            if (placement.text_anchor) command.rotation_degrees = placement.text_anchor->rotation_degrees;
            const bool drawn = label(output, point, command, labelScale, placement.text_anchor);
            output.visibility = primary;
            if (depth) {
                for (auto i = first; i < output.layers[text_layer].size(); ++i) {
                    output.layers[text_layer][i].soundingUnit = unit;
                }
            }
            if (feature_name) {
                name_drawn |= drawn;
            } else {
                label_drawn |= drawn;
            }
            const auto obstacles = light_description ? LightLabelObstacles{geometry.geographic_ray_end(),
                                                                            directional_flare}
                                                     : LightLabelObstacles{};
            // Bottom material can share a position with an anchor. Let the
            // label use the next free row while the symbol stays fixed.
            const bool coastalText = community && (point.acronym == "SBDARE" || point.acronym == "LNDELV");
            const bool movable = !placement.text_anchor &&
                (feature_name || light_description || inland_chainage || coastalText ||
                 (chart1 && point.acronym == "DISMAR"));
            if (!chart1 || !alternateUnit()) {
                output.label_footprint(text_layer, first, order, -static_cast<float>(priority), movable, obstacles);
            }
            if (location && light_description && drawn) {
                ++location->descriptions;
            }
        };
        try {
            const auto primitive = point.acronym == "RESARE" || point.acronym == "SWPARE" ? 3 : 1;
            const bool hasDepth = rules.point(point, rule, topmark, primitive, location ? location->descriptions : 0,
                emit, text, colocated_light, additional_sectors, depthVariants ? std::optional{unit} : std::nullopt);
            if (hasDepth) {
                for (const auto alternate : {SoundingUnit::feet, SoundingUnit::fathoms}) {
                    unit = alternate;
                    placement = {.max_scale = max_scale, .world_units_per_pixel = point.world_units_per_pixel};
                    rules.point(point, rule, topmark, primitive, 0, emit, text, colocated_light, additional_sectors, unit);
                }
                unit = SoundingUnit::metres;
            }
            if (light && (!symbol_drawn || (visibility_layout && !primary_drawn))) {
                // Geometric sectors and rings follow a bounded primary flare
                // through collision layout. The flare retains the true anchor.
                EncPoint flare = point;
                std::erase_if(flare.attributes, [&](const auto& item) {
                    return item.first == Field{"VALNMR"}.in(point.native_s101);
                });
                placement = {.max_scale = max_scale, .world_units_per_pixel = point.world_units_per_pixel};
                rules.point(flare, "LightAllAround", std::nullopt, 1, location->descriptions,
                            emit, [&](std::string_view label, int priority, bool description, bool depth) {
                                if (!label_drawn) {
                                    text(label, priority, description, depth);
                                }
                            }, colocated_light);
            }
        } catch (const std::runtime_error& error) {
            ++output.stats.rule_errors;
            if (diagnostic_rules.insert(rule).second) {
                std::clog << "S-101 rule " << rule << ": " << error.what() << '\n';
            }
            if (!symbol_drawn && !label_drawn && !name_drawn) {
                output.emit(missing_symbol, point.x, point.y,
                            {.max_scale = max_scale, .world_units_per_pixel = point.world_units_per_pixel}, false);
            }
        }
        if (!name_drawn) name_drawn = emit_name(point, max_scale, named_point);
        if (lightController) {
            for (auto i = firstRun; i < scene.pointRuns.size(); ++i) scene.pointRuns[i].controller = *lightController;
        }
        if (symbol_drawn || label_drawn || name_drawn || !signal_caption.empty()) {
            output.stats.mapped_points += 1 + additional_sectors.size();
        }
        if (!signal_caption.empty()) paper_signals.push_back({&point, max_scale, std::move(signal_caption)});
    }
    trackTriangles();

    // Treat co-located equipment captions as one decluttering footprint so
    // each encoded horn, whistle or Racon remains visible in the printed stack.
    const auto signal_key = [](const SignalCaption& caption) {
        return std::tuple(position_key(*caption.point), caption.max_scale, caption.point->world_units_per_pixel);
    };
    std::ranges::stable_sort(paper_signals, {}, signal_key);
    constexpr float text_size = 2.4F;
    const auto& metrics = chart1_font_metrics();
    const float row_pitch = (metrics.ascent_mm + metrics.descent_mm) * text_size / chart1_reference_text_mm +
                            2 * label_gap / portrayal_pixels_per_mm;
    for (auto signal = paper_signals.begin(); signal != paper_signals.end();) {
        const auto position = position_key(*signal->point);
        output.sourceOrder = signal->point->sourceOrder;
        float y = -5;
        while (signal != paper_signals.end() && position_key(*signal->point) == position) {
            const auto key = signal_key(*signal);
            const auto first = output.layers[text_layer].size();
            do {
                output.source_record = signal->point->source_record;
                Chart1PointInstruction caption{};
                caption.text = signal->text;
                caption.offset_x_mm = 4;
                caption.offset_y_mm = y;
                caption.text_body_mm = text_size;
                label(output, *signal->point, caption, signal->max_scale);
                y -= row_pitch;
                ++signal;
            } while (signal != paper_signals.end() && signal_key(*signal) == key);
            output.label_footprint(text_layer, first, LabelOrder::other, 0, true, {}, true);
        }
    }

    if (chart1 && chartOneLabels) {
        std::array<std::size_t, std::tuple_size_v<decltype(output.layers)>> starts{};
        auto end = symbols.size();
        for (std::size_t i = 0; i < starts.size(); ++i) {
            starts[i] = end;
            end += output.layers[i].size();
        }
        auto& ids = chartOneLabels->ids;
        ids.resize(end);
        for (const auto& label : output.labels) {
            const auto ray = label.light.ray_end;
            auto& layer = output.layers[label.layer];
            // Paper captions are appended after regular labels in geographic
            // anchor order. Ordinary labels retain their source order.
            const auto order = label.paperCaption ? position_key(label.x, label.y) : layer[label.first].sourceOrder;
            const auto id = chartOneLabels->save({
                .pixels = label.pixels, .anchor = {label.x, label.y},
                .worldUnitsPerPixel = label.world_units_per_pixel,
                .lightRayEnd = ray ? std::optional(Point{ray->x, ray->y}) : std::nullopt,
                .lightFlare = label.light.flare, .sourceOrder = order,
                .rank = label.rank, .order = static_cast<std::uint8_t>(label.order), .movable = label.movable,
                .paperCaption = label.paperCaption,
            });
            const auto start = ids.begin() + starts[label.layer];
            std::fill(start + label.first, start + label.last, id);
        }
    } else if (runtimeLayers && !chart1) {
        output.prepare_view_labels();
    } else {
        layout_labels(output, scene.compilation_scale, chart1);
    }
    // The mesh may page in a sector without its offscreen point tiles. Retain
    // the emitted support's own scale and portrayal rules with the light.
    std::map<std::pair<std::uint64_t, std::uint64_t>, VisibilityMetadata> sectorSupports;
    for (const auto& run : scene.pointRuns) {
        const auto& controller = run.controller;
        if (controller.visibility.parent && controller.visibility.parent != controller.visibility.feature) {
            sectorSupports.try_emplace({controller.visibility.parent,
                position_key(static_cast<float>(controller.anchor.x), static_cast<float>(controller.anchor.y))});
        }
    }
    if (!sectorSupports.empty()) {
        for (const auto& layer : output.layers) {
            for (const auto& symbol : layer) {
                const auto& visibility = symbol.visibility;
                if (symbol.layer != ChartLayer::symbols ||
                    (symbol.layout_kind != LayoutKind::aid && symbol.layout_kind != LayoutKind::symbol) ||
                    (visibility.parent && visibility.parent != visibility.feature)) continue;
                const auto found = sectorSupports.find({visibility.feature, position_key(symbol.x, symbol.y)});
                if (found != sectorSupports.end() && !found->second.feature) found->second = visibility;
            }
        }
        for (auto& run : scene.pointRuns) {
            auto& controller = run.controller;
            if (!controller.visibility.parent) continue;
            const auto found = sectorSupports.find({controller.visibility.parent,
                position_key(static_cast<float>(controller.anchor.x), static_cast<float>(controller.anchor.y))});
            if (found != sectorSupports.end()) controller.support = found->second;
        }
    }
    std::size_t count = 0;
    for (const auto& layer : output.layers) {
        count += layer.size();
    }
    symbols.reserve(symbols.size() + count);
    for (const auto& layer : output.layers) {
        symbols.insert(symbols.end(), layer.begin(), layer.end());
    }
    return output.stats;
}

} // namespace chart
