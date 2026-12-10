/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "render/overlay_scene.hpp"
#include "render/screen_layout.hpp"

#include <geos_c.h>
#include <ogr_geometry.h>

#include <cmath>
#include <numbers>
#include <stdexcept>
#include <tuple>
#include <type_traits>
#include <utility>

namespace chart {
namespace {

using Shape = std::variant<OverlayPoint, OverlayPolyline, OverlayPolygon>;

bool finite(Point point) { return std::isfinite(point.x) && std::isfinite(point.y); }

bool geographic(GeoPoint point) {
    return std::isfinite(point.longitude) && std::isfinite(point.latitude) && std::abs(point.latitude) <= 90;
}

void require(bool valid) {
    if (!valid) throw std::invalid_argument("Invalid dynamic chart overlay");
}

GeoPoint geographic(const OGRPoint& point) { return {point.getX(), point.getY()}; }

std::vector<GeoPoint> geographic(const OGRLineString& line) {
    std::vector<GeoPoint> points;
    points.reserve(static_cast<std::size_t>(line.getNumPoints()));
    for (int vertex = 0; vertex < line.getNumPoints(); ++vertex) {
        points.push_back({line.getX(vertex), line.getY(vertex)});
    }
    return points;
}

void appendShapes(const OGRGeometry& geometry, std::vector<Shape>& shapes) {
    if (geometry.IsEmpty()) return;
    switch (wkbFlatten(geometry.getGeometryType())) {
    case wkbPoint:
        shapes.emplace_back(OverlayPoint{geographic(*geometry.toPoint())});
        break;
    case wkbLineString:
        shapes.emplace_back(OverlayPolyline{geographic(*geometry.toLineString())});
        break;
    case wkbPolygon: {
        const auto& polygon = *geometry.toPolygon();
        OverlayPolygon area;
        area.rings.push_back(geographic(*polygon.getExteriorRing()));
        for (int index = 0; index < polygon.getNumInteriorRings(); ++index) {
            area.rings.push_back(geographic(*polygon.getInteriorRing(index)));
        }
        shapes.emplace_back(std::move(area));
        break;
    }
    case wkbMultiPoint:
    case wkbMultiLineString:
    case wkbMultiPolygon:
    case wkbGeometryCollection:
        for (const auto* part : *geometry.toGeometryCollection()) appendShapes(*part, shapes);
        break;
    default:
        throw std::invalid_argument("Unsupported ENC highlight geometry");
    }
}

std::uint32_t tint(std::uint32_t rgba, double opacity) {
    return (rgba & 0x00ff'ffffU) | (static_cast<std::uint32_t>(std::lround((rgba >> 24U) * opacity)) << 24U);
}

struct OverlayPaint {
    const ChartCoordinates& coordinates;
    const OverlayStyle& style;
    const OverlayPolicy& policy;
    const OverlayScene::ElevationSampler& sampleElevation;
    double worldCenter;
    std::vector<Vertex>& vertices;
    Bounds bounds;

    [[nodiscard]] Point screen(Point point) const {
        switch (policy.depth) {
        case OverlayDepth::seaLevel: return coordinates.screenAtProjected(point);
        case OverlayDepth::terrain:
            return sampleElevation ? coordinates.screenAtRelief(point, sampleElevation(point))
                                   : coordinates.screenAtProjected(point);
        case OverlayDepth::elevation: return coordinates.screenAtRelief(point, policy.elevationMetres);
        }
        return coordinates.screenAtProjected(point);
    }

    [[nodiscard]] Point projected(GeoPoint point) const {
        return nearestWorldCopy(toProjected(point), worldCenter);
    }

    void vertex(Point point, std::uint32_t rgba, float u = -1, float v = 0) {
        bounds.include(point);
        vertices.push_back({static_cast<float>(point.x), static_cast<float>(point.y), 0, 0, rgba, u, v});
    }

    void triangle(Point a, Point b, Point c, std::uint32_t rgba) {
        if (rgba >> 24U) {
            vertex(a, rgba);
            vertex(b, rgba);
            vertex(c, rgba);
        }
    }

    void quad(Point a, Point b, Point c, Point d, std::uint32_t rgba) {
        triangle(a, b, c, rgba);
        triangle(c, b, d, rgba);
    }

    void segment(Point a, Point b, std::uint32_t rgba, double width) {
        const auto dx = b.x - a.x, dy = b.y - a.y;
        const auto length = std::hypot(dx, dy);
        if (!(length > 0 && width > 0)) return;
        const auto scale = width / (2 * length);
        const Point side{-dy * scale, dx * scale};
        quad({a.x + side.x, a.y + side.y}, {a.x - side.x, a.y - side.y},
             {b.x + side.x, b.y + side.y}, {b.x - side.x, b.y - side.y}, rgba);
    }

    void stroke(std::span<const Point> points, bool closed = false) {
        const auto ink = tint(style.stroke, style.opacity);
        for (std::size_t i = 1; i < points.size(); ++i) segment(points[i - 1], points[i], ink, style.lineWidthPixels);
        if (closed && points.front() != points.back()) {
            segment(points.back(), points.front(), ink, style.lineWidthPixels);
        }
    }

    [[nodiscard]] std::vector<Point> path(std::span<const GeoPoint> points, double reference) const {
        std::vector<Point> result;
        result.reserve(points.size());
        for (const auto point : points) {
            const auto p = nearestWorldCopy(toProjected(point), reference);
            result.push_back(screen(p));
            reference = p.x;
        }
        return result;
    }

    void dot(Point center) {
        const auto radius = style.sizePixels * 0.5;
        const auto ink = tint(style.fill >> 24U ? style.fill : style.stroke, style.opacity);
        constexpr int sides = 20;
        const auto point = [&](int index) {
            const auto angle = index * 2 * std::numbers::pi / sides;
            return Point{center.x + radius * std::cos(angle), center.y + radius * std::sin(angle)};
        };
        for (int i = 0; i < sides; ++i) triangle(center, point(i), point(i + 1), ink);
    }

    void symbol(const OverlaySymbol& glyph) {
        const auto anchor = projected(glyph.position);
        const auto forward = nearestWorldCopy(toProjected(geodesicDirect(glyph.position, glyph.bearingDegrees, 100)),
                                              anchor.x);
        const auto center = screen(anchor);
        // Bearing follows chart rotation and tilt, while the artwork stays a fixed logical size.
        const auto next = coordinates.screenAtProjected(forward);
        const auto flat = coordinates.screenAtProjected(anchor);
        const auto angle = std::atan2(next.x - flat.x, flat.y - next.y);
        const auto cosine = std::cos(angle), sine = std::sin(angle);
        const auto point = [&](double x, double y) {
            const double scale = style.sizePixels * 0.5;
            return Point{center.x + (x * cosine - y * sine) * scale,
                         center.y + (x * sine + y * cosine) * scale};
        };
        const auto fill = tint(style.fill >> 24U ? style.fill : style.stroke, style.opacity);
        switch (glyph.glyph) {
        case OverlayGlyph::arrow: {
            const std::array contour{point(0, -1), point(0.72, 0.8), point(0, 0.48), point(-0.72, 0.8)};
            triangle(contour[0], contour[1], contour[2], fill);
            triangle(contour[0], contour[2], contour[3], fill);
            if (style.fill >> 24U) stroke(contour, true);
            break;
        }
        case OverlayGlyph::diamond: {
            const std::array contour{point(0, -1), point(0.75, 0), point(0, 1), point(-0.75, 0)};
            triangle(contour[0], contour[1], contour[2], fill);
            triangle(contour[0], contour[2], contour[3], fill);
            if (style.fill >> 24U) stroke(contour, true);
            break;
        }
        case OverlayGlyph::cross:
            segment(point(0, -1), point(0, 1), fill, style.lineWidthPixels);
            segment(point(-1, 0), point(1, 0), fill, style.lineWidthPixels);
            break;
        }
    }

    void polygon(const OverlayPolygon& area) {
        OGRPolygon polygon;
        const double reference = projected(area.rings.front().front()).x;
        for (const auto& ring : area.rings) {
            const auto pixels = path(ring, reference);
            OGRLinearRing boundary;
            for (const auto point : pixels) boundary.addPoint(point.x, point.y);
            boundary.closeRings();
            polygon.addRing(&boundary);
        }
        const auto color = tint(style.fill, style.opacity);
        if (color >> 24U) {
            const std::unique_ptr<GEOSContextHandle_HS, decltype(&GEOS_finish_r)> context(GEOS_init_r(), GEOS_finish_r);
            const auto ctx = context.get();
            if (ctx) {
                const auto destroy = [ctx](GEOSGeometry* shape) { GEOSGeom_destroy_r(ctx, shape); };
                using Geometry = std::unique_ptr<GEOSGeometry, decltype(destroy)>;
                Geometry shape(polygon.exportToGEOS(ctx), destroy);
                if (shape && GEOSisValid_r(ctx, shape.get()) != 1) shape.reset(GEOSMakeValid_r(ctx, shape.get()));
                const Geometry mesh(shape ? GEOSConstrainedDelaunayTriangulation_r(ctx, shape.get()) : nullptr, destroy);
                if (mesh) {
                    for (int i = 0, count = GEOSGetNumGeometries_r(ctx, mesh.get()); i < count; ++i) {
                        const auto* face = GEOSGetGeometryN_r(ctx, mesh.get(), i);
                        const auto* ring = GEOSGetExteriorRing_r(ctx, face);
                        const auto* coords = ring ? GEOSGeom_getCoordSeq_r(ctx, ring) : nullptr;
                        std::array<Point, 3> points;
                        bool valid = coords != nullptr;
                        for (unsigned j = 0; valid && j < points.size(); ++j) {
                            valid = GEOSCoordSeq_getXY_r(ctx, coords, j, &points[j].x, &points[j].y) != 0;
                        }
                        if (valid) triangle(points[0], points[1], points[2], color);
                    }
                }
            }
        }
        for (const auto& ring : area.rings) stroke(path(ring, reference), true);
    }

    void text(Point center, std::span<const TextRun> runs) {
        constexpr double baseSize = 11;
        const auto scale = style.sizePixels / baseSize;
        for (const auto& run : runs) {
            const auto ink = tint(style.stroke, style.opacity * run.alpha / 255.0);
            const auto x = center.x + run.x * scale;
            const auto y = center.y - run.y * scale;
            const auto end = x + run.length * scale;
            quad({x, y}, {end, y}, {x, y + scale}, {end, y + scale}, ink);
        }
    }

    void raster(const OverlayRaster& raster) {
        const auto reference = projected(raster.corners.front()).x;
        const auto ink = tint(color(255, 255, 255), style.opacity);
        std::array<Point, 4> corners;
        for (std::size_t i = 0; i < corners.size(); ++i) {
            corners[i] = screen(nearestWorldCopy(toProjected(raster.corners[i]), reference));
        }
        for (const std::size_t i : {0, 1, 2, 2, 1, 3}) {
            vertex(corners[i], ink, static_cast<float>(i % 2), static_cast<float>(i / 2));
        }
    }
};

bool close(Bounds bounds, Point point, double tolerance) {
    return point.x >= bounds.west - tolerance && point.x <= bounds.east + tolerance &&
           point.y >= bounds.south - tolerance && point.y <= bounds.north + tolerance;
}

double edgeDistance(Point a, Point b, Point point) {
    const auto x = b.x - a.x, y = b.y - a.y;
    const auto length = x * x + y * y;
    const auto fraction = length > 0 ? std::clamp(((point.x - a.x) * x + (point.y - a.y) * y) / length, 0., 1.) : 0;
    return std::hypot(point.x - a.x - x * fraction, point.y - a.y - y * fraction);
}

double triangleDistance(std::span<const Vertex, 3> triangle, Point point) {
    const Point a{triangle[0].x, triangle[0].y}, b{triangle[1].x, triangle[1].y}, c{triangle[2].x, triangle[2].y};
    const auto side = [](Point p, Point q, Point test) {
        return (q.x - p.x) * (test.y - p.y) - (q.y - p.y) * (test.x - p.x);
    };
    const auto u = side(a, b, point), v = side(b, c, point), w = side(c, a, point);
    if (side(a, b, c) != 0 && ((u >= 0 && v >= 0 && w >= 0) || (u <= 0 && v <= 0 && w <= 0))) return 0;
    return std::min({edgeDistance(a, b, point), edgeDistance(b, c, point), edgeDistance(c, a, point)});
}

} // namespace

OverlayScene::Entry OverlayScene::prepare(DynamicOverlay overlay) {
    const auto& s = overlay.style;
    require(overlay.id != 0 && std::isfinite(s.lineWidthPixels) && s.lineWidthPixels >= 0 &&
            std::isfinite(s.sizePixels) && s.sizePixels > 0 && std::isfinite(s.opacity) &&
            s.opacity >= 0 && s.opacity <= 1 && std::isfinite(overlay.policy.elevationMetres));
    Entry entry{std::move(overlay), {}, {}};
    const auto validPoints = [](std::span<const GeoPoint> points) {
        return std::ranges::all_of(points, [](GeoPoint point) { return geographic(point); });
    };
    std::visit([&]<class T>(const T& geometry) {
        if constexpr (std::is_same_v<T, OverlaySymbol>) {
            require(geographic(geometry.position) && std::isfinite(geometry.bearingDegrees));
        } else if constexpr (std::is_same_v<T, OverlayCircle>) {
            require(geographic(geometry.center) && std::isfinite(geometry.radiusMetres) && geometry.radiusMetres > 0 &&
                    std::isfinite(geometry.startBearingDegrees) && std::isfinite(geometry.sweepDegrees) &&
                    geometry.sweepDegrees != 0 && std::abs(geometry.sweepDegrees) <= 360);
            const int steps = static_cast<int>(std::ceil(std::abs(geometry.sweepDegrees) / 2.5));
            OverlayPolyline path;
            path.points.reserve(steps + 1);
            for (int i = 0; i <= steps; ++i) {
                const auto bearing = geometry.startBearingDegrees + geometry.sweepDegrees * i / steps;
                path.points.push_back(geodesicDirect(geometry.center, bearing, geometry.radiusMetres));
            }
            if (std::abs(geometry.sweepDegrees) == 360 && s.fill >> 24U) {
                entry.geometry.emplace_back(OverlayPolygon{{std::move(path.points)}});
            } else {
                entry.geometry.emplace_back(std::move(path));
            }
        } else if constexpr (std::is_same_v<T, OverlayText> || std::is_same_v<T, OverlayAnnotation>) {
            if constexpr (std::is_same_v<T, OverlayText>) {
                require(geographic(geometry.position) && finite(geometry.offsetPixels));
            } else {
                require(finite(geometry.position));
            }
            entry.text = rasterizeEncLabel(geometry.text);
        } else if constexpr (std::is_same_v<T, OverlayRaster>) {
            require(validPoints(geometry.corners) && geometry.image && geometry.image->width && geometry.image->height);
            require(geometry.image->rgba.size() % 4 == 0 &&
                    static_cast<std::uint64_t>(geometry.image->width) * geometry.image->height ==
                        geometry.image->rgba.size() / 4);
        } else if constexpr (std::is_same_v<T, OverlayHighlight>) {
            OGRGeometry* geometryRaw{};
            const auto status = OGRGeometryFactory::createFromWkb(geometry.geographicWkb.data(), nullptr,
                &geometryRaw, geometry.geographicWkb.size(), wkbVariantIso);
            const std::unique_ptr<OGRGeometry, decltype(&OGRGeometryFactory::destroyGeometry)> shape(
                geometryRaw, OGRGeometryFactory::destroyGeometry);
            require(status == OGRERR_NONE && shape);
            appendShapes(*shape, entry.geometry);
        } else {
            entry.geometry.emplace_back(geometry);
        }
    }, entry.overlay.geometry);
    for (const auto& shape : entry.geometry) {
        std::visit([&]<class T>(const T& geometry) {
            if constexpr (std::is_same_v<T, OverlayPoint>) require(geographic(geometry.position));
            else if constexpr (std::is_same_v<T, OverlayPolyline>) require(geometry.points.size() >= 2 && validPoints(geometry.points));
            else {
                require(!geometry.rings.empty());
                for (const auto& ring : geometry.rings) require(ring.size() >= 3 && validPoints(ring));
            }
        }, shape);
    }
    return entry;
}

void OverlayScene::apply(OverlayBatch batch) {
    std::map<OverlayId, Entry> staged;
    for (auto& overlay : batch.upsert) {
        const auto id = overlay.id;
        staged.insert_or_assign(id, prepare(std::move(overlay)));
    }
    for (const auto id : batch.remove) entries_.erase(id);
    while (!staged.empty()) {
        auto next = staged.extract(staged.begin());
        entries_.erase(next.key());
        entries_.insert(std::move(next));
    }
}

bool OverlayScene::containsImage(const OverlayImage* image) const {
    return std::ranges::any_of(entries_, [&](const auto& entry) {
        const auto* raster = std::get_if<OverlayRaster>(&entry.second.overlay.geometry);
        return raster && raster->image.get() == image;
    });
}

void OverlayScene::project(const ChartCoordinates& coordinates, View view, Point size,
                           std::span<const Bounds> occupied, const ElevationSampler& sampleElevation) {
    vertices_.clear();
    draws_.clear();
    reserved_.clear();
    candidates_.clear();
    for (const auto& [key, entry] : entries_) {
        if (entry.overlay.policy.visible && entry.overlay.style.opacity > 0) candidates_.push_back(&entry);
    }
    if (candidates_.empty()) return;
    std::ranges::sort(candidates_, {}, [](const Entry* entry) {
        const auto& e = entry->overlay;
        return std::tuple{e.policy.safetyCritical, e.policy.priority, e.policy.zOrder, e.id};
    });
    const Bounds screen{0, 0, size.x, size.y};
    ScreenLayout layout(screen, occupied);
    for (auto it = candidates_.rbegin(); it != candidates_.rend(); ++it) {
        const auto& entry = **it;
        const auto& item = entry.overlay;
        const auto& policy = item.policy;
        const auto first = vertices_.size();
        OverlayPaint paint{coordinates, item.style, policy, sampleElevation, view.center.x, vertices_, {}};
        for (const auto& shape : entry.geometry) {
            std::visit([&]<class T>(const T& geometry) {
                if constexpr (std::is_same_v<T, OverlayPoint>) paint.dot(paint.screen(paint.projected(geometry.position)));
                else if constexpr (std::is_same_v<T, OverlayPolyline>) paint.stroke(paint.path(geometry.points, view.center.x));
                else paint.polygon(geometry);
            }, shape);
        }
        std::shared_ptr<const OverlayImage> image;
        std::visit([&]<class T>(const T& geometry) {
            if constexpr (std::is_same_v<T, OverlaySymbol>) {
                paint.symbol(geometry);
            } else if constexpr (std::is_same_v<T, OverlayText>) {
                auto anchor = paint.screen(paint.projected(geometry.position));
                anchor.x += geometry.offsetPixels.x;
                anchor.y += geometry.offsetPixels.y;
                paint.text(anchor, entry.text);
            } else if constexpr (std::is_same_v<T, OverlayAnnotation>) {
                paint.text(geometry.position, entry.text);
            } else if constexpr (std::is_same_v<T, OverlayRaster>) {
                image = geometry.image;
                paint.raster(geometry);
            }
        }, item.geometry);
        const auto bounds = paint.bounds;
        const bool reserve = policy.safetyCritical || policy.collision == OverlayCollision::reserve;
        const bool avoid = !reserve && policy.collision == OverlayCollision::avoid;
        const auto kind = reserve ? LayoutKind::aid : LayoutKind::text;
        if (vertices_.size() == first || !bounds.intersects(screen) ||
            ((reserve || avoid) && !layout.place(bounds, bounds.center(), kind))) {
            vertices_.resize(first);
            continue;
        }
        if (reserve || avoid) reserved_.push_back(bounds);
        if (vertices_.size() > std::numeric_limits<std::uint32_t>::max()) {
            throw std::runtime_error("Overlay scene exceeds Vulkan's vertex count limit");
        }
        draws_.push_back({item.id, bounds, static_cast<std::uint32_t>(first),
                          static_cast<std::uint32_t>(vertices_.size() - first), policy.pickable, std::move(image)});
    }
    std::ranges::sort(draws_, {}, [&](const OverlayDraw& draw) {
        const auto& policy = entries_.at(draw.id).overlay.policy;
        return std::tuple{policy.safetyCritical, policy.zOrder, policy.priority, draw.id};
    });
    sortedVertices_.clear();
    sortedVertices_.reserve(vertices_.size());
    for (auto& draw : draws_) {
        const auto first = vertices_.begin() + draw.firstVertex;
        draw.firstVertex = static_cast<std::uint32_t>(sortedVertices_.size());
        sortedVertices_.insert(sortedVertices_.end(), first, first + draw.vertexCount);
    }
    vertices_.swap(sortedVertices_);
}

std::vector<OverlayHit> OverlayScene::pick(Point point, double tolerance) const {
    if (!finite(point) || !(tolerance >= 0 && std::isfinite(tolerance))) return {};
    std::vector<OverlayHit> hits;
    for (auto it = draws_.rbegin(); it != draws_.rend(); ++it) {
        const auto& draw = *it;
        if (!draw.pickable || !close(draw.bounds, point, tolerance)) continue;
        auto distance = std::numeric_limits<double>::infinity();
        for (auto i = draw.firstVertex; i < draw.firstVertex + draw.vertexCount; i += 3) {
            distance = std::min(distance, triangleDistance(std::span<const Vertex, 3>(vertices_.data() + i, 3), point));
            if (distance == 0) break;
        }
        if (distance <= tolerance) hits.push_back({draw.id, distance});
    }
    return hits;
}

} // namespace chart
