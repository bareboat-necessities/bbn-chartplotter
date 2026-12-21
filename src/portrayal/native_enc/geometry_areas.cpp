/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "portrayal/native_enc/detail.hpp"

namespace chart {

namespace native_enc_detail {

void GeometryReader::polygon(const OGRPolygon& source, std::string_view acronym, const OGRFeature& feature,
             const Style& style) {
    const auto component = polygonComponent_++;
    const auto* exterior = source.getExteriorRing();
    if (!exterior) {
        return;
    }

    if (style.edge || !style.catalogue_strokes.empty() || !style.complex_line.empty()) {
        if (acronym != "M_NSYS" || !coincides_with_coverage(*exterior)) {
            line(*exterior, style);
        }
        for (int i = 0; i < source.getNumInteriorRings(); ++i) {
            line(*source.getInteriorRing(i), style);
        }
    }

    if (!style.fill && !style.surface_symbol && style.pattern_fill.empty() &&
        style.catalogue_fills.empty() && style.catalogue_symbols.empty() && style.catalogue_text.empty() &&
        !style.place_name) {
        return;
    }
    // Keep tiny areas on the fast in-process triangulation path. Cached
    // fills contain positions only. Colors, scale and source ordinals are
    // assigned after running the current catalogue rules.
    const auto* digest = areaGeometry_ && !deferredPaint_ && style.fill &&
                         source.WkbSize() >= (max_area_part_coordinates * 2 * sizeof(double))
        ? &areaGeometryDigest() : nullptr;
    const auto maxScale = stricter_scale_limit(style.max_scale, style.fill_max_scale);
    const auto replayed = digest && areaGeometry_->replay(*digest, origin_, component,
        [&](std::span<const AreaGeometryCache::Position> points) {
            auto& output = areaOutput(style);
            for (const auto& [x, y] : points) {
                output.push_back(vertex({x, y}, style.fill, maxScale));
                geometry_bounds_.include({x, y});
            }
        });
    if (replayed && !style.surface_symbol && style.pattern_fill.empty() && style.catalogue_fills.empty() &&
        style.catalogue_symbols.empty() && style.catalogue_text.empty() && !style.place_name) return;
    if (auto projected = projectPolygon(source)) {
        fill_and_symbol(*projected, acronym, feature, style, digest, component, replayed);
    } else if (!replayed) {
        rejected_polygons_ += style.fill != 0;
    }
}

std::optional<OGRPolygon> GeometryReader::projectPolygon(const OGRPolygon& source) const {
    OGRPolygon projected;
    const auto* exterior = source.getExteriorRing();
    if (!exterior || !add_projected_ring(projected, *exterior)) return {};
    for (int i = 0; i < source.getNumInteriorRings(); ++i) {
        if (!add_projected_ring(projected, *source.getInteriorRing(i))) return {};
    }
    return projected;
}

bool GeometryReader::coincides_with_coverage(const OGRLinearRing& ring) const {
    if (coverage_.empty()) {
        return false;
    }
    Bounds exterior;
    for (int index = 0; index < ring.getNumPoints(); ++index) {
        const auto point = project(ring, index);
        if (finite(point)) {
            exterior.include(point);
        }
    }
    const auto a = exterior.frame();
    const auto b = coverage_.frame();
    constexpr double tolerance = 0.5;
    return std::abs(a.min_x - b.min_x) <= tolerance && std::abs(a.min_y - b.min_y) <= tolerance &&
           std::abs(a.max_x - b.max_x) <= tolerance && std::abs(a.max_y - b.max_y) <= tolerance;
}

bool GeometryReader::add_projected_ring(OGRPolygon& polygon, const OGRLinearRing& source, bool match_vertices) const {
    const auto sourceCount = source.getNumPoints();
    auto ring = std::make_unique<OGRLinearRing>();
    ring->setNumPoints(sourceCount, false);
    if (ring->getNumPoints() != sourceCount) return false;
    int count = 0;
    XY previous{};
    for (int i = 0; i < sourceCount; ++i) {
        auto position = project(source, i);
        if (!finite(position)) {
            return false;
        }
        if (match_vertices) {
            position = {static_cast<float>(position.x), static_cast<float>(position.y)};
        }
        if (count == 0 || position.x != previous.x || position.y != previous.y) {
            ring->setPoint(count++, position.x, position.y);
            previous = position;
        }
    }
    if (count != sourceCount) ring->setNumPoints(count, false);
    ring->closeRings();
    if (ring->getNumPoints() < 4) {
        return false;
    }
    return polygon.addRingDirectly(ring.release()) == OGRERR_NONE;
}

void GeometryReader::fill_and_symbol(const OGRPolygon& polygon, std::string_view acronym,
                     const OGRFeature& feature, const Style& style, const AreaGeometryCache::Digest* digest,
                     std::size_t component, bool replayed) {
    const auto ctx = geos_.context;
    GeosGeometry shape(polygon.exportToGEOS(ctx), GeosDeleter{ctx});
    if (!shape) {
        rejected_polygons_ += style.fill != 0;
        return;
    }

    if (patterns_) {
        const auto paint_pattern = [&](std::string_view name, float rule_limit) {
            if (const auto pattern = patterns_->parsed().fills.find(std::string(name)); pattern != patterns_->parsed().fills.end()) {
                patterned_fill(polygon, pattern->second, stricter_scale_limit(style.max_scale, rule_limit));
            }
        };
        if (!style.pattern_fill.empty()) {
            paint_pattern(style.pattern_fill, 0);
        }
        for (const auto& pattern : style.catalogue_fills) {
            paint_pattern(pattern.name, pattern.max_scale);
        }
    }

    if (style.fill && !replayed) {
        auto& output = areaOutput(style);
        const auto start = output.size();
        const auto max_scale = stricter_scale_limit(style.max_scale, style.fill_max_scale);
        if (!append_area_triangles(shape.get(), style.fill, max_scale, output, digest, component)) {
            GeosGeometry triangulation(GEOSConstrainedDelaunayTriangulation_r(ctx, shape.get()),
                                       GeosDeleter{ctx});
            if (!triangulation) {
                GeosGeometry repaired(GEOSMakeValid_r(ctx, shape.get()), GeosDeleter{ctx});
                if (repaired) {
                    shape = std::move(repaired);
                    triangulation.reset(GEOSConstrainedDelaunayTriangulation_r(ctx, shape.get()));
                }
            }
            if (triangulation) append_triangles(triangulation.get(), style.fill, max_scale, output);
        }
        rejected_polygons_ += output.size() == start;
    }

    GeosGeometry location(nullptr, GeosDeleter{ctx});
    const bool catalogue_marks_present = !style.catalogue_symbols.empty() || !style.catalogue_text.empty();
    if (catalogue_marks_present || style.place_name || style.surface_symbol) {
        location.reset(GEOSPointOnSurface_r(ctx, shape.get()));
        XY position{};
        if ((catalogue_marks_present || style.place_name) && location &&
            GEOSGeomGetX_r(ctx, location.get(), &position.x) &&
            GEOSGeomGetY_r(ctx, location.get(), &position.y) && finite(position)) {
            double area = 0;
            if (style.place_name && GEOSArea_r(ctx, shape.get(), &area) &&
                style.place_name->consider(position, area) && acronym == "FAIRWY") {
                fairway_area_labels(polygon, shape.get(), *style.place_name);
            }
            catalogue_marks(position, feature, style, acronym);
        }
    }
    if (style.surface_symbol) {
        place_symbol(std::move(shape), location, acronym, feature);
    } else if (!community_ && acronym == "DEPARE") {
        if (const auto minimum = number(feature, "DRVAL1")) {
            surrounding_depths_.area(std::move(shape), *minimum);
        }
    }
}

bool GeometryReader::append_area_triangles(const GEOSGeometry* area, Color color, float max_scale, VertexBatch& output,
                           const AreaGeometryCache::Digest* digest, std::size_t component) {
    const auto ctx = geos_.context;
    const auto count = GEOSGetNumCoordinates_r(ctx, area);
    if (count < min_certified_coordinates || GEOSisValid_r(ctx, area) != 1) return false;
    checkPortrayalStop(stop_);
    const bool small = count <= max_area_part_coordinates;
    if (small && !digest) return append_certified_area(area, static_cast<unsigned>(count), color, max_scale, output);

    // Commit a complete area at once. Provisional batches live only
    // until this polygon is accepted. Reuse one spill file across rings.
    auto available = areaBufferBytes_;
    VertexBatch staged;
    if (!small && !area_triangle_file_.empty()) {
        staged.spillTo(area_triangle_file_, &available, &areaSpill_);
    }
    const auto previous_bounds = geometry_bounds_;
    const auto accepted = small ? append_certified_area(area, static_cast<unsigned>(count), color, max_scale, staged)
                                : triangulate_area_part(area, color, max_scale, staged, 0);
    if (!accepted || staged.size() == 0) {
        geometry_bounds_ = previous_bounds;
        return false;
    }

    // Cache only successful triangulations of original valid areas.
    // The fallback can repair and replace the shape used by catalogue marks.
    std::size_t chunk{};
    staged.replay([&](std::span<const ChartVertex> vertices) {
        if (digest) areaGeometry_->append(*digest, origin_, component, chunk++, vertices);
        output.append(vertices);
    }, stop_);
    if (digest) areaGeometry_->complete(*digest, origin_, component, chunk);
    return true;
}

GeosGeometry GeometryReader::clip_area(const GEOSGeometry* area, const chart::Bounds& bounds) const {
    const auto ctx = geos_.context;
    GeosGeometry clipped(GEOSClipByRect_r(ctx, area, bounds.west, bounds.south, bounds.east, bounds.north),
                         GeosDeleter{ctx});
    if (clipped && GEOSisValid_r(ctx, clipped.get()) == 1) return clipped;
    // Fast rectangle clipping may return invalid rings where it meets
    // holes or shared vertices. Use a full intersection for those cuts.
    GeosGeometry rectangle(GEOSGeom_createRectangle_r(ctx, bounds.west, bounds.south, bounds.east, bounds.north),
                           GeosDeleter{ctx});
    clipped.reset(rectangle ? GEOSIntersection_r(ctx, area, rectangle.get()) : nullptr);
    if (clipped && GEOSisValid_r(ctx, clipped.get()) != 1) clipped.reset();
    return clipped;
}

bool GeometryReader::append_certified_area(const GEOSGeometry* area, unsigned coordinate_count, Color color,
                           float max_scale, VertexBatch& output) {
    const auto ctx = geos_.context;
    using Coordinate = std::array<double, 2>;
    using Ring = std::vector<Coordinate>;
    using Index = std::uint32_t;
    std::vector<Ring> rings;
    std::vector<Coordinate> vertices;
    std::vector<std::uint32_t> edges;
    vertices.reserve(coordinate_count);
    edges.reserve(coordinate_count * 5);
    const auto edge = [&](Index from, Index to) {
        const auto lo = std::min(from, to);
        const auto hi = std::max(from, to);
        edges.push_back((lo * coordinate_count + hi) * 2 + (from < to));
    };
    const auto append_ring = [&](const GEOSGeometry* ring, bool exterior) {
        const auto* seq = ring ? GEOSGeom_getCoordSeq_r(ctx, ring) : nullptr;
        unsigned size{};
        char ccw{};
        if (!seq || !GEOSCoordSeq_getSize_r(ctx, seq, &size) || size < 4 ||
            !GEOSCoordSeq_isCCW_r(ctx, seq, &ccw)) return false;
        const auto start = static_cast<Index>(vertices.size());
        auto& points = rings.emplace_back(size - 1);
        for (Index i = 0; i < points.size(); ++i) {
            auto& [x, y] = points[i];
            if (!GEOSCoordSeq_getXY_r(ctx, seq, i, &x, &y) || !std::isfinite(x) || !std::isfinite(y)) return false;
            vertices.push_back(points[i]);
            const auto current = start + i;
            const auto next = start + (i + 1) % static_cast<Index>(points.size());
            if ((ccw != 0) == exterior) edge(next, current);
            else edge(current, next);
        }
        return true;
    };
    if (!append_ring(GEOSGetExteriorRing_r(ctx, area), true)) return false;
    const auto holes = GEOSGetNumInteriorRings_r(ctx, area);
    if (holes < 0) return false;
    for (int i = 0; i < holes; ++i) {
        if (!append_ring(GEOSGetInteriorRingN_r(ctx, area, i), false)) return false;
    }
    auto indices = mapbox::earcut<Index>(rings);
    if (indices.empty() || indices.size() % 3 != 0 ||
        indices.size() > 3 * (vertices.size() + 2 * static_cast<unsigned>(holes) - 2)) return false;
    for (std::size_t i = 0; i < indices.size(); i += 3) {
        auto& a = indices[i];
        auto& b = indices[i + 1];
        auto& c = indices[i + 2];
        if (std::max({a, b, c}) >= vertices.size()) return false;
        const auto orient = GEOSOrientationIndex_r(ctx, vertices[a][0], vertices[a][1], vertices[b][0], vertices[b][1],
                                                   vertices[c][0], vertices[c][1]);
        if (orient == -1) std::swap(b, c);
        else if (orient != 1) return false;
        edge(a, b);
        edge(b, c);
        edge(c, a);
    }
    // Positive triangles cover the same region as the source exactly if
    // their directed interior edges cancel and only its rings remain.
    std::ranges::sort(edges);
    for (std::size_t i = 0; i < edges.size();) {
        const auto key = edges[i] / 2;
        int winding = 0;
        do {
            winding += (edges[i++] & 1) ? 1 : -1;
        } while (i < edges.size() && edges[i] / 2 == key);
        if (winding) return false;
    }
    // No provisional vertex array is needed after all edges cancel.
    for (const auto index : indices) {
        const auto& [x, y] = vertices[index];
        const XY position{x, y};
        output.push_back(vertex(position, color, max_scale));
        geometry_bounds_.include(position);
    }
    return true;
}

bool GeometryReader::triangulate_area_part(const GEOSGeometry* area, Color color, float max_scale,
                           VertexBatch& output, unsigned level) {
    checkPortrayalStop(stop_);
    const auto ctx = geos_.context;
    const auto type = GEOSGeomTypeId_r(ctx, area);
    if (type == GEOS_GEOMETRYCOLLECTION || type == GEOS_MULTIPOLYGON) {
        const auto count = GEOSGetNumGeometries_r(ctx, area);
        if (count < 0) return false;
        // A clip can yield many disjoint polygons. Unpacking that result
        // is not another spatial cut. Charging both exhausted the split
        // budget early and retriangulated the entire parent in memory.
        for (int index = 0; index < count; ++index) {
            const auto* part = GEOSGetGeometryN_r(ctx, area, index);
            if (!part || !triangulate_area_part(part, color, max_scale, output, level)) return false;
        }
        return true;
    }
    if (type < 0) return false;
    // The intersection of a block edge and an adjacent polygon can be a
    // line or point. It has no area to fill.
    if (type != GEOS_POLYGON || GEOSisEmpty_r(ctx, area) == 1) return true;
    const auto count = GEOSGetNumCoordinates_r(ctx, area);
    if (count < 0) return false;
    if (count >= min_certified_coordinates && count <= max_certified_coordinates &&
        append_certified_area(area, static_cast<unsigned>(count), color, max_scale, output)) {
        return true;
    }
    if (count <= max_area_part_coordinates) {
        const GeosGeometry triangles(GEOSConstrainedDelaunayTriangulation_r(ctx, area), GeosDeleter{ctx});
        if (!triangles) return false;
        const auto start = output.size();
        append_triangles(triangles.get(), color, max_scale, output);
        return output.size() != start;
    }

    chart::Bounds bounds;
    if (level >= 20 || !GEOSGeom_getExtent_r(ctx, area, &bounds.west, &bounds.south, &bounds.east, &bounds.north)) {
        return false;
    }
    auto first = bounds;
    auto second = bounds;
    if (bounds.east - bounds.west >= bounds.north - bounds.south) {
        const auto mid = std::midpoint(bounds.west, bounds.east);
        if (!(mid > bounds.west && mid < bounds.east)) return false;
        first.east = second.west = mid;
    } else {
        const auto mid = std::midpoint(bounds.south, bounds.north);
        if (!(mid > bounds.south && mid < bounds.north)) return false;
        first.north = second.south = mid;
    }
    // Output is provisional until the whole area passes. Keep just one
    // child alive per cut, even for very large shoreline polygons.
    double total{}, left{}, right{};
    if (!GEOSArea_r(ctx, area, &total) || !(total > 0)) return false;
    {
        const auto lower = clip_area(area, first);
        if (!lower || !GEOSArea_r(ctx, lower.get(), &left) ||
            !triangulate_area_part(lower.get(), color, max_scale, output, level + 1)) return false;
    }
    const auto upper = clip_area(area, second);
    if (!upper || !GEOSArea_r(ctx, upper.get(), &right) ||
        std::abs((left + right) - total) > total * 1e-8) return false;
    return triangulate_area_part(upper.get(), color, max_scale, output, level + 1);
}

void GeometryReader::fairway_area_labels(const OGRPolygon& polygon, const GEOSGeometry* shape, PlaceName& name) const {
    OGREnvelope bounds;
    polygon.getEnvelope(&bounds);
    const double width = bounds.MaxX - bounds.MinX;
    const double height = bounds.MaxY - bounds.MinY;
    const bool horizontal = width >= height;
    const double span = std::max(width, height);
    const auto spacing = fairway_label_spacing_mm * metres_per_mm_;
    const auto sections = fairway_sections(span, spacing);
    if (sections < 2) return;

    // Take an interior point in each strip so a partial view can still show the channel name.
    const auto ctx = geos_.context;
    for (int section = 0; section < sections; ++section) {
        const auto start = span * section / sections;
        const auto end = span * (section + 1) / sections;
        GeosGeometry clipped(GEOSClipByRect_r(ctx, shape,
            bounds.MinX + (horizontal ? start : 0), bounds.MinY + (horizontal ? 0 : start),
            horizontal ? bounds.MinX + end : bounds.MaxX, horizontal ? bounds.MaxY : bounds.MinY + end),
            GeosDeleter{ctx});
        if (!clipped) continue;
        const GeosGeometry location(GEOSPointOnSurface_r(ctx, clipped.get()), GeosDeleter{ctx});
        XY position{};
        if (location && GEOSGeomGetX_r(ctx, location.get(), &position.x) &&
            GEOSGeomGetY_r(ctx, location.get(), &position.y) && GEOSContains_r(ctx, shape, location.get()) == 1) {
            name.repeat(position, spacing);
        }
    }
}

void GeometryReader::patterned_fill(const OGRPolygon& polygon, const Chart1Fill& pattern, float max_scale) {
    if (!patterns_->symbol_atlas) {
        return;
    }
    const auto& symbols = patterns_->symbol_atlas->symbols;
    const auto sprite = symbols.find(pattern.glyph);
    if (sprite == symbols.end()) {
        return;
    }
    OGREnvelope envelope;
    polygon.getEnvelope(&envelope);
    const auto* ring = polygon.getExteriorRing();
    if (!ring) {
        return;
    }
    bool rectangle = ring->getNumPoints() == 5 && polygon.getNumInteriorRings() == 0;
    for (int index = 0; rectangle && index < 4; ++index) {
        // All four edges must follow the axes and use the full envelope.
        const auto x = ring->getX(index);
        const auto y = ring->getY(index);
        rectangle = (x == envelope.MinX || x == envelope.MaxX) &&
                    (y == envelope.MinY || y == envelope.MaxY) &&
                    ((x == ring->getX(index + 1)) != (y == ring->getY(index + 1)));
    }
    const ChartBounds clip{static_cast<float>(envelope.MinX), static_cast<float>(envelope.MinY),
                           static_cast<float>(envelope.MaxX), static_cast<float>(envelope.MaxY)};
    geometry_bounds_.include({envelope.MinX, envelope.MinY});
    geometry_bounds_.include({envelope.MaxX, envelope.MaxY});
    const auto step_x = pattern.repeat_x * metres_per_mm_;
    const auto step_y = pattern.repeat_y * metres_per_mm_;
    const auto stagger_x = pattern.stagger_x * metres_per_mm_;
    const auto ctx = geos_.context;
    GeosGeometry shape(rectangle ? nullptr : polygon.exportToGEOS(ctx), GeosDeleter{ctx});
    if (shape && GEOSisValid_r(ctx, shape.get()) != 1) {
        shape.reset(GEOSMakeValid_r(ctx, shape.get()));
    }
    const auto release = [ctx](const GEOSPreparedGeometry* prepared) {
        GEOSPreparedGeom_destroy_r(ctx, prepared);
    };
    const std::unique_ptr<const GEOSPreparedGeometry, decltype(release)> prepared(
        shape ? GEOSPrepare_r(ctx, shape.get()) : nullptr, release);
    const auto scale = static_cast<float>(metres_per_mm_) / portrayal_pixels_per_mm;
    const auto& glyph = sprite->second;
    const double width = glyph.width * scale;
    const double height = glyph.height * scale;
    const auto emit_tile = [&](XY center) {
        if (rectangle) {
            motif(center, pattern.glyph, max_scale, metres_per_mm_, 0, clip);
            return;
        }
        const double left = static_cast<float>(center.x) - static_cast<double>(glyph.anchor_x) * scale;
        const double top = static_cast<float>(center.y) + static_cast<double>(glyph.anchor_y) * scale;
        const GeosGeometry tile(GEOSGeom_createRectangle_r(ctx, left, top - height, left + width, top),
                                GeosDeleter{ctx});
        if (!prepared || !tile) {
            return;
        }
        if (GEOSPreparedCovers_r(ctx, prepared.get(), tile.get()) == 1) {
            motif(center, pattern.glyph, max_scale, metres_per_mm_, 0, clip);
            return;
        }
        if (GEOSPreparedIntersects_r(ctx, prepared.get(), tile.get()) != 1) {
            return;
        }
        const GeosGeometry clipped(GEOSIntersection_r(ctx, shape.get(), tile.get()), GeosDeleter{ctx});
        const GeosGeometry mesh(clipped ? GEOSConstrainedDelaunayTriangulation_r(ctx, clipped.get()) : nullptr,
                                GeosDeleter{ctx});
        if (mesh) {
            const auto quantize = [](double fraction) {
                return static_cast<std::uint16_t>(std::lround(std::clamp(fraction, 0.0, 1.0) *
                                                             symbol_clip_extent));
            };
            for_each_triangle(mesh.get(), [&](const std::array<XY, 3>& vertices) {
                SymbolClipTriangle triangle{};
                for (std::size_t i = 0; i < vertices.size(); ++i) {
                    triangle[2 * i] = quantize((vertices[i].x - left) / width);
                    triangle[2 * i + 1] = quantize((top - vertices[i].y) / height);
                }
                if (triangle != SymbolClipTriangle{}) {
                    motif(center, pattern.glyph, max_scale, metres_per_mm_, 0, clip, triangle);
                }
            });
        }
    };
    if (stagger_x != 0) {
        // Center a tile on each narrow sample to display its complete glyph,
        // and preserve the catalogue lattice's stagger in adjacent rows.
        const XY centre{(envelope.MinX + envelope.MaxX) / 2, (envelope.MinY + envelope.MaxY) / 2};
        const auto columns = std::ceil((envelope.MaxX - envelope.MinX) / (2 * step_x)) + 1;
        const auto rows = std::ceil((envelope.MaxY - envelope.MinY) / (2 * step_y)) + 1;
        if ((2 * columns + 1) * (2 * rows + 1) > chart1_repeat_limit) {
            throw std::runtime_error("Chart 1 area exceeds the pattern repetition limit");
        }
        for (auto row = -static_cast<int>(rows); row <= static_cast<int>(rows); ++row) {
            const auto row_x = std::remainder(row * stagger_x, step_x);
            for (auto column = -static_cast<int>(columns); column <= static_cast<int>(columns); ++column) {
                emit_tile({centre.x + column * step_x + row_x, centre.y + row * step_y});
            }
        }
        return;
    }
    const auto columns = std::ceil((envelope.MaxX - envelope.MinX) / step_x) + 1;
    const auto rows = std::ceil((envelope.MaxY - envelope.MinY) / step_y) + 1;
    if (columns * rows > chart1_repeat_limit) {
        throw std::runtime_error("Chart 1 area exceeds the pattern repetition limit");
    }
    for (std::size_t row = 0; row < static_cast<std::size_t>(rows); ++row) {
        for (std::size_t column = 0; column < static_cast<std::size_t>(columns); ++column) {
            emit_tile({envelope.MinX + column * step_x, envelope.MinY + row * step_y});
        }
    }
}

void GeometryReader::place_symbol(GeosGeometry shape, const GeosGeometry& location,
                  std::string_view acronym, const OGRFeature& feature) {
    const auto ctx = geos_.context;
    XY position{};
    if (location && GEOSGeomGetX_r(ctx, location.get(), &position.x) &&
        GEOSGeomGetY_r(ctx, location.get(), &position.y) && finite(position)) {
        if (!underwater_hazard(acronym)) shape.reset();
        symbol(position, acronym, feature, std::move(shape));
    }
}

void GeometryReader::append_triangles(const GEOSGeometry* triangulation, Color color, float max_scale,
                      VertexBatch& output) {
    for_each_triangle(triangulation, [&](const std::array<XY, 3>& positions) {
        for (const auto position : positions) {
            output.push_back(vertex(position, color, max_scale));
            geometry_bounds_.include(position);
        }
    });
}

} // namespace native_enc_detail

} // namespace chart
