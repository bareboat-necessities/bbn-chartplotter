/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "render/renderer_impl.hpp"
#include "render/window_scale.hpp"

namespace chart {
namespace {

double cross(Point a, Point b) {
    return a.x * b.y - a.y * b.x;
}

Point minus(Point a, Point b) {
    return {a.x - b.x, a.y - b.y};
}

double triangleDistance(const std::array<Point, 3>& corners, const Vertex* vertices,
                        Point probe, double tolerance, const PickAlpha* atlas) {
    const auto noHit = std::numeric_limits<double>::infinity();
    Bounds bounds;
    for (Point corner : corners) bounds.include(corner);
    if (probe.x < bounds.west - tolerance || probe.x > bounds.east + tolerance ||
        probe.y < bounds.south - tolerance || probe.y > bounds.north + tolerance) return noHit;
    const auto a = minus(corners[1], corners[0]);
    const auto b = minus(corners[2], corners[0]);
    const double area = cross(a, b);
    if (std::abs(area) < 1e-10) return noHit;
    if (((vertices[0].rgba | vertices[1].rgba | vertices[2].rgba) >> 24U) == 0) return noHit;
    const bool textured = vertices[0].u >= 0;
    if (textured && !atlas) return noHit;
    const auto painted = [&](Point sample) {
        const auto offset = minus(sample, corners[0]);
        const double w1 = cross(offset, b) / area;
        const double w2 = cross(a, offset) / area;
        const double w0 = 1 - w1 - w2;
        if (std::min({w0, w1, w2}) < -1e-8) return false;
        if (!textured) return true;
        const double u = w0 * vertices[0].u + w1 * vertices[1].u + w2 * vertices[2].u;
        const double v = w0 * vertices[0].v + w1 * vertices[1].v + w2 * vertices[2].v;
        return atlas->sample(u, v) > 0;
    };
    if (painted(probe)) return 0;
    double distance = noHit;
    // Solid geometry permits exact distance to the triangle edges. For glyphs,
    // sample only actual ink near the probe, excluding transparent padding.
    if (textured) {
        const int extent = static_cast<int>(std::ceil(tolerance));
        for (int y = -extent; y <= extent; ++y) {
            for (int x = -extent; x <= extent; ++x) {
                const double offset = std::hypot(x, y);
                if (offset <= tolerance && offset < distance && painted({probe.x + x, probe.y + y})) {
                    distance = offset;
                }
            }
        }
    } else {
        for (std::size_t i = 0; i < corners.size(); ++i) {
            const auto start = corners[i];
            const auto edge = minus(corners[(i + 1) % corners.size()], start);
            const auto fromStart = minus(probe, start);
            const auto edgeDistance = dot(edge, edge);
            if (edgeDistance == 0) continue;
            const auto along = std::clamp(dot(fromStart, edge) / edgeDistance, 0.0, 1.0);
            distance = std::min(distance, std::hypot(fromStart.x - along * edge.x, fromStart.y - along * edge.y));
        }
    }
    return distance <= tolerance ? distance : noHit;
}

} // namespace

PresentedPick Renderer::Impl::pick(Point pixel, double tolerance, PixelSpace space) const {
    PresentedPick result;
    if (!hasPresentedView_ || !std::isfinite(pixel.x) || !std::isfinite(pixel.y) ||
        !std::isfinite(tolerance) || tolerance < 0) return result;
    tolerance = std::min(tolerance, 32.0);
    const auto& frame = presentedView_;
    if (space == PixelSpace::logical) {
        // The window can have a new scale that is not on screen yet.
        const auto scale = windowScale(window_) / frame.windowScale;
        pixel = {pixel.x * scale, pixel.y * scale};
        tolerance *= scale;
    }
    const ChartCoordinates coordinates(frame.camera, frame.logical, frame.framebuffer);
    const auto logical = space == PixelSpace::framebuffer ? coordinates.framebufferToLogical(pixel) : pixel;
    if (logical.x < 0 || logical.x >= frame.logical.x || logical.y < 0 || logical.y >= frame.logical.y) return result;
    const auto projected = coordinates.projectedAtScreen(logical);
    result.chartPlane = toGeographic(projected);
    result.overlays = pickOverlays(logical, tolerance);
    if (frame.raster) {
        const auto bounds = *frame.raster;
        const auto point = nearestWorldCopy(projected, bounds.center().x);
        if (bounds.west <= point.x && point.x <= bounds.east &&
            bounds.south <= point.y && point.y <= bounds.north) {
            if (!frame.rasterAlpha) {
                result.truncated = true;
                return result;
            }
            result.rasterCoversChart = frame.rasterAlpha->sample(
                (point.x - bounds.west) / (bounds.east - bounds.west),
                (bounds.north - point.y) / (bounds.north - bounds.south)) >= 255;
        }
        if (result.rasterCoversChart) return result;
    }

    constexpr std::size_t limit = 64;
    const Point centered{logical.x - frame.logical.x * 0.5, frame.logical.y * 0.5 - logical.y};
    const auto basis = viewBasis(frame.camera);
    auto probeView = frame.camera;
    probeView.center = projected;
    std::vector<std::optional<bool>> pointVisible(frame.charts.size());
    // Rings paint above every symbol, but they are thin and wide. A symbol
    // they cross stays the first hit, ahead of the light the ring belongs to.
    std::vector<ChartFeaturePick> figures;
    const auto finish = [&] {
        result.chartFeatures.insert(result.chartFeatures.end(), figures.begin(), figures.end());
        figures.clear();
    };
    const auto fillAt = [&](const VisibleTile& fill, Point point) {
        if (fill.tile->order != coverageTileOrder) return false;
        const auto& page = frame.charts[*fill.chartIndex]->meshPage;
        if (page && !chartPageIntersects(*page, {point.x, point.y, point.x, point.y})) return false;
        const auto& tile = *fill.tile;
        const Point local{point.x - tile.origin.x - fill.shift, point.y - tile.origin.y};
        const Point unshifted{point.x - fill.shift, point.y};
        if (unshifted.x < tile.bounds.west || unshifted.x > tile.bounds.east ||
            unshifted.y < tile.bounds.south || unshifted.y > tile.bounds.north) return false;
        const auto end = fill.firstVertex + fill.vertexCount;
        for (auto vertex = fill.firstVertex; vertex < end; vertex += 3) {
            const auto triangle = tile.vertices.triangle(vertex);
            const std::array<Point, 3> corners{{{triangle[0].x, triangle[0].y},
                {triangle[1].x, triangle[1].y}, {triangle[2].x, triangle[2].y}}};
            if (triangleDistance(corners, triangle.data(), local, 0, nullptr) == 0) return true;
        }
        return false;
    };
    const auto covered = [&](std::size_t index, Point point) {
        if (!coverageContains(*frame.charts[index], point)) return true;
        return std::ranges::any_of(frame.tiles, [&](const VisibleTile& fill) {
            return *fill.chartIndex > index && fillAt(fill, point);
        });
    };
    for (std::size_t i = frame.tiles.size(); i > 0; --i) {
        const auto& draw = frame.tiles[i - 1];
        if (draw.tile->featureRanges.empty()) continue;
        const auto index = *draw.chartIndex;
        const auto& chart = *frame.charts[index];
        if (!chart.generation) continue;
        if (chart.meshPage && !chartPageIntersects(*chart.meshPage,
                {projected.x, projected.y, projected.x, projected.y})) continue;
        const auto& tile = *draw.tile;
        const ViewFootprint nearProbe(probeView, {0, 0}, tolerance + symbolMargin(frame.symbolScale) +
            std::max(std::abs(draw.layoutOffset.x), std::abs(draw.layoutOffset.y)));
        if (!nearProbe.intersects(tile.bounds, draw.shift)) continue;
        const auto origin = Point{tile.origin.x + draw.shift, tile.origin.y};
        const auto offsets = chartOffsets(tile.layer, frame.relief && i > frame.reliefAreaCount);
        const auto at = [&](const Vertex& vertex) {
            const auto p = annotationPixel(vertex, origin, frame.camera, basis, offsets, draw.glyphScale);
            return Point{p.x + draw.layoutOffset.x, p.y + draw.layoutOffset.y};
        };
        const auto anchor = [&](const Vertex& vertex) { return Point{origin.x + vertex.x, origin.y + vertex.y}; };
        const auto drawEnd = draw.firstVertex + draw.vertexCount;
        const auto begin = std::ranges::lower_bound(tile.featureRanges, draw.firstVertex + 1, {},
            [](const FeatureRange& range) { return range.firstVertex + range.vertexCount; });
        auto range = std::ranges::lower_bound(begin, tile.featureRanges.end(), drawEnd, {}, &FeatureRange::firstVertex);
        while (range != begin) {
            --range;
            const auto first = std::max(range->firstVertex, draw.firstVertex);
            const auto end = std::min(range->firstVertex + range->vertexCount, drawEnd);
            double best = std::numeric_limits<double>::infinity();
            Point position = projected;
            bool mark = false, figure = false;
            for (auto vertex = end; vertex > first && best > 0;) {
                vertex -= 3;
                const auto triangle = tile.vertices.triangle(vertex);
                if (triangle[0].u >= 0 && !frame.atlasAlpha) result.truncated = true;
                const auto distance = triangleDistance({at(triangle[0]), at(triangle[1]), at(triangle[2])},
                    triangle.data(), centered, tolerance, frame.atlasAlpha.get());
                if (distance >= best) continue;
                // A light figure is masked where a higher chart covers it, like
                // map geometry, even though its triangles share one anchor.
                const bool anchored = !isDisplayFigure(triangle[0]) &&
                    triangle[0].x == triangle[1].x && triangle[0].x == triangle[2].x &&
                    triangle[0].y == triangle[1].y && triangle[0].y == triangle[2].y;
                if (draw.aboveCoverage) {
                    // Painted over the finer charts, so it is picked there too.
                } else if (anchored) {
                    if (covered(index, anchor(triangle[0]))) continue;
                } else {
                    if (!pointVisible[index]) pointVisible[index] = !covered(index, projected);
                    if (!*pointVisible[index]) continue;
                }
                best = distance;
                position = anchored ? anchor(triangle[0]) : projected;
                mark = anchored;
                figure = isDisplayFigure(triangle[0]);
            }
            if (!std::isfinite(best)) continue;
            const auto ordinal = static_cast<std::size_t>(range->record - 1);
            std::optional<SoundingPick> sounding;
            if (tile.layer == ChartLayer::soundings) {
                sounding = SoundingPick{toGeographic(anchor(tile.vertices[range->firstVertex])),
                    std::isfinite(range->soundingDepth) ? std::optional<double>{range->soundingDepth} : std::nullopt};
            }
            const auto alreadyPicked = [&](const ChartFeaturePick& hit) {
                return hit.generation == chart.generation && hit.ordinal == ordinal && hit.sounding == sounding;
            };
            if (std::ranges::any_of(result.chartFeatures, alreadyPicked)) continue;
            // A symbol replaces its own ring, and at the limit any other one.
            if (const auto ring = std::ranges::find_if(figures, alreadyPicked); ring != figures.end()) {
                if (!mark) continue;
                figures.erase(ring);
            } else if (result.chartFeatures.size() + figures.size() == limit) {
                result.truncated = true;
                if (figures.empty() || (!mark && !figure)) {
                    finish();
                    return result;
                }
                if (figure) continue;
                figures.pop_back();
            }
            if (!mark && !figure) finish();
            auto& hits = figure ? figures : result.chartFeatures;
            hits.push_back({chart.generation, ordinal, sounding, best, toGeographic(position), mark});
        }
    }
    finish();
    if (result.chartFeatures.empty() && !frame.chartRasters.empty() &&
        std::ranges::none_of(frame.tiles, [&](const VisibleTile& fill) { return fillAt(fill, projected); })) {
        for (const auto& draw : frame.chartRasters | std::views::reverse) {
            const auto& raster = draw.tile ? draw.tile->raster : draw.chart->rasterPage->raster;
            if (!rasterCovers(raster, draw.bounds, projected)) continue;
            result.rasterChart = draw.chart;
            break;
        }
    }
    return result;
}

} // namespace chart
