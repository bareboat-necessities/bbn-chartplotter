/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "portrayal/native_enc/detail.hpp"

namespace chart {

namespace native_enc_detail {

void GeometryReader::line(const OGRLineString& source, const Style& style) {
    const auto* approximate = style.approximate_boundary;
    if ((!approximate && !style.masked) || source.getNumPoints() < 2) {
        line_run(source, style);
        return;
    }
    enum class Kind { ordinary, approximate, masked };
    const auto kind_at = [&](int end) {
        const auto segment = segment_at(source, end);
        if (style.masked && style.masked->contains(segment)) return Kind::masked;
        return approximate && approximate->segments.contains(segment) ? Kind::approximate : Kind::ordinary;
    };
    OGRLineString run;
    run.addPoint(source.getX(0), source.getY(0));
    auto kind = kind_at(1);
    const auto emit_run = [&] {
        if (kind == Kind::approximate) {
            for (const auto& stroke : approximate->strokes) line_stroke(run, stroke, style.max_scale);
        } else if (kind == Kind::ordinary) {
            line_run(run, style);
        }
    };
    for (int i = 1; i < source.getNumPoints(); ++i) {
        const auto next = kind_at(i);
        if (next != kind) {
            emit_run();
            run.empty();
            run.addPoint(source.getX(i - 1), source.getY(i - 1));
            kind = next;
        }
        run.addPoint(source.getX(i), source.getY(i));
    }
    emit_run();
}

void GeometryReader::line_run(const OGRLineString& source, const Style& style) {
    if (!style.catalogue_strokes.empty()) {
        for (const auto& stroke : style.catalogue_strokes) {
            line_stroke(source, stroke, style.max_scale);
        }
        return;
    }
    if (patterns_ && !style.complex_line.empty()) {
        const auto definition = patterns_->parsed().lines.find(std::string(style.complex_line));
        if (definition != patterns_->parsed().lines.end()) {
            for (const auto& stroke : definition->second) {
                line_stroke(source, stroke, style.max_scale);
            }
            return;
        }
    }
    if (patterns_ && style.dashed) {
        // S-101 PortrayalModel.lua SimpleLineStyle('dash') uses a 3.6 mm
        // segment in each 5.4 mm repeat interval.
        line_stroke(source, {.color = "CHGRD", .width = style.width_mm, .interval = 5.4,
                             .dashes = {{0, 3.6}}, .symbols = {}}, style.max_scale, style.edge);
        return;
    }
    if (patterns_ && style.width_mm > 0.32 && style.edge) {
        for (int index = 1; index < source.getNumPoints(); ++index) {
            stroke_segment(project(source, index - 1), project(source, index), style.edge,
                           style.width_mm * line_metres_per_mm_, style.max_scale);
        }
        return;
    }
    if (!style.edge || source.getNumPoints() < 2) {
        return;
    }
    auto& output = (deferredPaint_ ? deferredLines_ : lines_)[static_cast<std::size_t>(style.pass)];
    XY previous = project(source, 0);
    for (int i = 1; i < source.getNumPoints(); ++i) {
        const auto current = project(source, i);
        if (finite(previous) && finite(current) &&
            (current.x != previous.x || current.y != previous.y)) {
            const auto limit = style.banks
                ? stricter_scale_limit(style.max_scale, style.banks->limit(previous, current))
                : style.max_scale;
            output.push_back(vertex(previous, style.edge, limit));
            output.push_back(vertex(current, style.edge, limit));
            geometry_bounds_.include(previous);
            geometry_bounds_.include(current);
        }
        previous = current;
    }
}

void GeometryReader::motif(XY location, const std::string& glyph, float max_scale, double metres_per_mm, double rotation ,
           std::optional<ChartBounds> clip, SymbolClipTriangle triangle) {
    EncPoint point{static_cast<float>(location.x), static_cast<float>(location.y), "NEWOBJ", {},
                   EncMotif{.glyph = glyph,
                            .metres_per_mm = static_cast<float>(metres_per_mm),
                            .rotation_degrees = static_cast<float>(rotation),
                            .clip = clip,
                            .clip_triangle = triangle,
                            .max_scale = max_scale}};
    point.source_record = source_record_;
    emitPoint(std::move(point));
    if (!clip) {
        geometry_bounds_.include(location);
    }
}

void GeometryReader::stroke_segment(XY start, XY end, Color color, double width, float max_scale) {
    const XY delta{end.x - start.x, end.y - start.y};
    const auto length = std::hypot(delta.x, delta.y);
    if (!std::isfinite(length) || length <= 0 || width <= 0 || !color) {
        return;
    }
    const XY normal{-delta.y * width / (2 * length), delta.x * width / (2 * length)};
    const XY a{start.x + normal.x, start.y + normal.y};
    const XY b{start.x - normal.x, start.y - normal.y};
    const XY c{end.x + normal.x, end.y + normal.y};
    const XY d{end.x - normal.x, end.y - normal.y};
    for (const auto point : {a, b, c, b, c, d}) {
        auto rendered = vertex(point, color, max_scale);
        rendered.layer = ChartLayer::contours;
        (deferredPaint_ ? deferredStrokes_ : strokes_).push_back(rendered);
    }
    geometry_bounds_.include(start);
    geometry_bounds_.include(end);
}

void GeometryReader::line_stroke(const OGRLineString& source, const Chart1Stroke& stroke, float feature_limit,
                 Color override_color) {
    const auto interval = stroke.interval * line_metres_per_mm_;
    const auto color = override_color ? override_color : chart_one_color(stroke.color, patterns_);
    const auto max_scale = stricter_scale_limit(feature_limit, stroke.max_scale);
    double accumulated = 0;
    std::size_t repeats = 0;
    for (int index = 1; index < source.getNumPoints(); ++index) {
        const auto start = project(source, index - 1);
        const auto end = project(source, index);
        const XY delta{end.x - start.x, end.y - start.y};
        const auto length = std::hypot(delta.x, delta.y);
        if (!std::isfinite(length) || length == 0) {
            continue;
        }
        const XY along{delta.x / length, delta.y / length};
        const auto offset = stroke.offset * line_metres_per_mm_;
        const auto point_at = [&](double distance) {
            return XY{start.x + distance * along.x - offset * along.y,
                      start.y + distance * along.y + offset * along.x};
        };
        const auto pen_width = stroke.width * line_metres_per_mm_;
        if (interval <= 0) {
            stroke_segment(point_at(0), point_at(length), color, pen_width, max_scale);
        } else {
            const auto end_distance = accumulated + length;
            const auto rotation = std::atan2(-along.y, along.x) / degree;
            for (auto repeat = std::floor(accumulated / interval) * interval - interval;
                 repeat < end_distance; repeat += interval) {
                if (++repeats > chart1_repeat_limit) {
                    throw std::runtime_error("Chart 1 line exceeds the pattern repetition limit");
                }
                for (const auto& dash : stroke.dashes) {
                    const auto begin = repeat + dash.start * line_metres_per_mm_;
                    const auto finish = begin + dash.length * line_metres_per_mm_;
                    const auto visible_start = std::max(begin, accumulated);
                    const auto visible_end = std::min(finish, end_distance);
                    if (visible_start < visible_end) {
                        stroke_segment(point_at(visible_start - accumulated),
                                       point_at(visible_end - accumulated), color, pen_width, max_scale);
                    }
                }
                for (const auto& glyph : stroke.symbols) {
                    const auto glyph_position = repeat + glyph.position * line_metres_per_mm_;
                    if (!glyph.glyph.empty() && glyph_position >= accumulated && glyph_position < end_distance) {
                        motif(point_at(glyph_position - accumulated), glyph.glyph, max_scale,
                              line_metres_per_mm_, rotation);
                    }
                }
            }
        }
        accumulated += length;
    }
}

void GeometryReader::hazard_line(const OGRLineString& source, std::string_view acronym,
                 const ChartRow& feature) {
    OGRLineString projected;
    for (int i = 0; i < source.getNumPoints(); ++i) {
        const auto position = project(source, i);
        if (!finite(position)) {
            return;
        }
        projected.addPoint(position.x, position.y);
    }
    if (projected.getNumPoints() < 2) {
        return;
    }
    const auto ctx = geos_.context;
    GeosGeometry shape(projected.exportToGEOS(ctx), GeosDeleter{ctx});
    if (shape) {
        GeosGeometry location(GEOSInterpolateNormalized_r(ctx, shape.get(), 0.5), GeosDeleter{ctx});
        place_symbol(std::move(shape), location, acronym, feature);
    }
}

} // namespace native_enc_detail

} // namespace chart
