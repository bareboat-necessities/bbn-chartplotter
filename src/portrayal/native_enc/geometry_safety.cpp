/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "portrayal/native_enc/detail.hpp"

namespace chart {

namespace native_enc_detail {

void GeometryReader::addDepthArea(const OGRGeometry& geometry, double minimum) {
    const auto kind = wkbFlatten(geometry.getGeometryType());
    if (kind == wkbMultiPolygon || kind == wkbGeometryCollection) {
        for (const auto* part : *geometry.toGeometryCollection()) addDepthArea(*part, minimum);
        return;
    }
    if (kind != wkbPolygon) return;
    auto projected = projectPolygon(*geometry.toPolygon());
    if (!projected) return;
    const auto ctx = geos_.context;
    auto shape = GeosGeometry(projected->exportToGEOS(ctx), GeosDeleter{ctx});
    if (!shape) return;
    if (GEOSisValid_r(ctx, shape.get()) != 1) {
        if (auto repaired = GeosGeometry(GEOSMakeValid_r(ctx, shape.get()), GeosDeleter{ctx})) {
            shape = std::move(repaired);
        }
    }
    surrounding_depths_.area(std::move(shape), minimum);
}

ApproximateBoundary GeometryReader::approximate_boundary(const ChartRow& source, const EncPoint& source_attributes,
                                         int primitive, bool safety_line) {
    ApproximateBoundary result;
    result.segments = linked_approximate_segments(source, approximate_edges_, topology_);
    if (result.segments.empty()) return result;
    // One official rule evaluation supplies the stroke for all of the
    // approximate segments. Retain normal placement and fills on the whole feature.
    auto attributes = source_attributes;
    add(attributes, spatialQuality, "4");
    const bool foul = number(source, "CATOBS") == 7 || source.source().type == "FoulGround";
    if (attributes.acronym == "OBSTRN" && primitive == 3 && foul) {
        if (const auto stroke = patterns_->parsed().lines.find("LOWACC41"); stroke != patterns_->parsed().lines.end()) {
            result.strokes = stroke->second;
        }
    } else {
        // The OBSTRN07 curve rule supplies the low-accuracy variants for
        // an obstruction perimeter or a standalone obstruction line.
        const auto stroke_primitive = attributes.acronym == "OBSTRN" && primitive == 3 ? 2 : primitive;
        const auto commands = patterns_->geometry_portrayal->commands(attributes, stroke_primitive);
        result.strokes = expand_catalogue_commands(*patterns_, commands, Pass::boundaries, false, false)
                             .catalogue_strokes;
    }
    if (safety_line) {
        for (auto& stroke : result.strokes) {
            stroke.color = "DEPSC";
            stroke.width = 0.64;
            stroke.max_scale = 0;
        }
    }
    return result;
}

void GeometryReader::resolve_catalogue_style(const EncPoint& feature, int primitive, CatalogueCommands& commands,
                             Style& style, bool safety_line) {
    try {
        const auto expand = [&](std::size_t index, SoundingUnit unit) {
            return expand_catalogue_commands(*patterns_, commands[index], style.pass,
                settings_.shallow_pattern, settings_.show_contour_labels || safety_line, unit);
        };
        bool uses_depth = false;
        const auto primary = patterns_->runtimeDepthUnits ? std::optional{SoundingUnit::metres} : std::nullopt;
        auto& rules = *patterns_->geometry_portrayal;
        commands.front() = rules.commands(feature, primitive, primary, &uses_depth);
        auto resolved = expand(0, primary.value_or(SoundingUnit::any));
        const auto depth_mark = [](const auto& mark) { return mark.depth_unit == SoundingUnit::metres; };
        if (uses_depth && (std::ranges::any_of(resolved.catalogue_symbols, depth_mark) ||
                           std::ranges::any_of(resolved.catalogue_text, depth_mark))) {
            for (std::size_t i = 1; i < soundingUnits.size(); ++i) {
                const auto unit = soundingUnits[i];
                commands[i] = rules.commands(feature, primitive, unit);
                const auto alternate = expand(i, unit);
                for (const auto& mark : alternate.catalogue_symbols) {
                    if (mark.depth_unit == unit) resolved.catalogue_symbols.push_back(mark);
                }
                for (const auto& text : alternate.catalogue_text) {
                    if (text.depth_unit == unit) resolved.catalogue_text.push_back(text);
                }
            }
        }
        if (resolved.fill || !resolved.catalogue_strokes.empty() || !resolved.catalogue_fills.empty() ||
            !resolved.catalogue_symbols.empty() || !resolved.catalogue_text.empty()) {
            ++catalogue_geometries_;
        } else if (style.fill || style.edge || style.surface_symbol) {
            ++fallback_geometries_;
            fallback_classes_.insert(feature.acronym);
        }
        if (resolved.fill || !resolved.catalogue_strokes.empty() || !resolved.catalogue_fills.empty()) {
            if (resolved.fill) {
                style.fill = resolved.fill;
                style.fill_max_scale = resolved.fill_max_scale;
            }
            style.edge = 0;
            style.complex_line = {};
            style.dashed = false;
            style.pattern_fill = {};
            style.catalogue_strokes = std::move(resolved.catalogue_strokes);
            style.catalogue_fills = std::move(resolved.catalogue_fills);
        }
        if (!resolved.catalogue_symbols.empty()) {
            style.surface_symbol = false;
            style.catalogue_symbols = std::move(resolved.catalogue_symbols);
        }
        style.catalogue_text = std::move(resolved.catalogue_text);
    } catch (const std::runtime_error& error) {
        if (unsupported_geometry_rules_.insert(feature.acronym).second) {
            std::clog << "S-101 geometry rule " << feature.acronym << ": " << error.what() << '\n';
        }
    }
}

void GeometryReader::paint_deferred_hazards() {
    for (const auto& hazard : deferred_hazards_) {
        const auto& source = hazard.feature;
        const auto acronym = scene_.points[hazard.first_point].acronym;
        source_record_ = scene_.points[hazard.first_point].source_record;
        auto style = style_for(acronym, source, patterns_, settings_, safety_contour_);
        style.max_scale = feature_scale_limit(source);
        style.edge = patterns_->palette.from_day(style.edge);
        // Apply the catalogue with the data-derived surrounding-depth attribute.
        // Keeping an old representative point remains the fallback if the rule
        // returns neither a symbol nor a numerical label for this geometry.
        CatalogueCommands commands;
        ApproximateBoundary approximate;
        if (patterns_->geometry_portrayal) {
            resolve_catalogue_style(scene_.points[hazard.first_point], hazard.primitive, commands, style);
            approximate = approximate_boundary(source, scene_.points[hazard.first_point], hazard.primitive);
            style.approximate_boundary = approximate.strokes.empty() ? nullptr : &approximate;
        }
        style.surface_symbol = false;
        const auto masked = source.native() && topology_ ? topology_->maskedSegments(source) : std::set<SourceSegment>{};
        if (!masked.empty()) style.masked = &masked;
        placed_text(style, source, acronym);
        read_geometry(*source.geometry(), acronym, source, style, false);
        if (!style.catalogue_symbols.empty() || !style.catalogue_text.empty()) {
            for (auto i = hazard.first_point; i < hazard.end_point; ++i) {
                scene_.points[i].acronym.clear();
            }
        }
    }
    if (!deferred_hazards_.empty()) {
        deferred_hazards_.clear();
        if (!consumer_) std::erase_if(scene_.points, [](const EncPoint& point) { return point.acronym.empty(); });
    }
}

} // namespace native_enc_detail

} // namespace chart
