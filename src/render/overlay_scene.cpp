/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "render/overlay_scene.hpp"
#include "render/screen_layout.hpp"

#include <geos_c.h>
#include <ogr_geometry.h>

#include <cmath>
#include <numbers>
#include <optional>
#include <ranges>
#include <stdexcept>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>

namespace chart {
namespace {

using GeographicShape = std::variant<OverlayPoint, OverlayPolyline, OverlayPolygon>;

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

void appendShapes(const OGRGeometry& geometry, std::vector<GeographicShape>& shapes) {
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

bool roundedBox(const OverlayGeometry& geometry) {
    const auto* path = std::get_if<OverlayScreenPath>(&geometry);
    return path && (path->cornerRadius > 0 || path->cornerMark > 0);
}

// Rasterized from the display density, so a DPI change needs a new mesh.
bool dependsOnPixelScale(const DynamicOverlay& item) {
    const auto* path = std::get_if<OverlayScreenPath>(&item.geometry);
    return std::holds_alternative<OverlayAnnotation>(item.geometry) ||
        std::holds_alternative<OverlayText>(item.geometry) || roundedBox(item.geometry) ||
        (path && (!(item.style.fill >> 24U) || needsShapeCoverage(*path)));
}

std::uint32_t tint(std::uint32_t rgba, double opacity) {
    return (rgba & 0x00ff'ffffU) | (static_cast<std::uint32_t>(std::lround((rgba >> 24U) * opacity)) << 24U);
}

struct OverlayPaint {
    const ChartCoordinates& coordinates;
    const OverlayStyle& style;
    const OverlayPolicy& policy;
    const OverlayScene::TerrainProjector& projectTerrain;
    double worldShift;
    std::vector<Vertex>& vertices;
    ResourceReservation& charge;
    Bounds bounds;

    [[nodiscard]] Point screen(Point point) const {
        switch (policy.depth) {
        case OverlayDepth::seaLevel: return coordinates.screenAtProjected(point);
        case OverlayDepth::terrain:
            return projectTerrain ? projectTerrain(point) : coordinates.screenAtProjected(point);
        case OverlayDepth::elevation: return coordinates.screenAtRelief(point, policy.elevationMetres);
        }
        return coordinates.screenAtProjected(point);
    }

    [[nodiscard]] Point projected(Point point) const {
        return screen({point.x + worldShift, point.y});
    }

    void vertex(Point point, std::uint32_t rgba, float u = -1, float v = 0) {
        if (vertices.size() == vertices.capacity()) {
            const auto capacity = std::max<std::size_t>(8, vertices.capacity() * 2);
            const auto priority = policy.safetyCritical ? Priority::criticalOverlay : Priority::visibleChart;
            if (!charge.tryGrow((capacity - vertices.capacity()) * sizeof(Vertex), priority)) {
                throw ResourcePressure("Overlay mesh exceeds the managed CPU budget");
            }
            vertices.reserve(capacity);
        }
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

    // Fade each edge over one physical pixel in the vertex colors. This keeps
    // corners smooth with a single Vulkan sample and needs no texture.
    void roundedBox(Bounds area, double radius, double mark, Point pixelsPerLogical) {
        // Work in physical pixels. Whole-pixel edges keep straight sides sharp.
        const Bounds box{std::round(area.west * pixelsPerLogical.x), std::round(area.south * pixelsPerLogical.y),
                         std::round(area.east * pixelsPerLogical.x), std::round(area.north * pixelsPerLogical.y)};
        const auto scale = std::min(pixelsPerLogical.x, pixelsPerLogical.y);
        const auto limit = std::min(box.east - box.west, box.north - box.south) * .5;
        if (!(limit > 0)) return;
        radius = std::min(radius * scale, limit);
        // Leave room for the arc and the faded edges on both sides of it.
        if (mark > 0) mark = std::max(std::min(mark * scale, limit * 2), radius + 3);
        // Keep each chord within about 1/10 pixel of its arc.
        const auto steps = static_cast<int>(std::clamp(std::ceil(1.8 * std::sqrt(radius)), 2., 32.));
        const auto count = static_cast<std::size_t>(mark > 0 ? steps + 3 : 4 * (steps + 1));
        const auto contour = [&](double inset) {
            inset = std::min(inset, limit);
            const auto center = std::max(radius, inset);
            const auto arc = std::max(0., radius - inset);
            std::vector<Point> points;
            points.reserve(count);
            const auto add = [&](double x, double y) {
                points.push_back({x / pixelsPerLogical.x, y / pixelsPerLogical.y});
            };
            // Where the inset diagonal meets the inset top and right sides.
            const auto cut = mark - inset * (1 + std::numbers::sqrt2);
            if (mark > 0) add(box.east - cut, box.south + inset);
            for (int corner = mark > 0 ? 1 : 0; corner < (mark > 0 ? 2 : 4); ++corner) {
                const Point middle{corner == 0 || corner == 3 ? box.west + center : box.east - center,
                                   corner < 2 ? box.south + center : box.north - center};
                for (int step = 0; step <= steps; ++step) {
                    const auto angle = (corner + 2 + static_cast<double>(step) / steps) * std::numbers::pi / 2;
                    add(middle.x + arc * std::cos(angle), middle.y + arc * std::sin(angle));
                }
            }
            if (mark > 0) add(box.east - inset, box.south + cut);
            return points;
        };
        const auto band = [&](const std::vector<Point>& outer, std::uint32_t outerInk,
                              const std::vector<Point>& inner, std::uint32_t innerInk) {
            for (std::size_t i = 0; i < count; ++i) {
                const auto next = (i + 1) % count;
                vertex(outer[i], outerInk);
                vertex(outer[next], outerInk);
                vertex(inner[i], innerInk);
                vertex(inner[i], innerInk);
                vertex(outer[next], outerInk);
                vertex(inner[next], innerInk);
            }
        };
        const auto clear = [](std::uint32_t ink) { return ink & 0x00ff'ffffU; };
        const auto fill = tint(style.fill, style.opacity);
        const auto ink = tint(style.stroke, style.opacity);
        // A border in the fill color would blend translucent ink twice.
        const bool border = ink >> 24U && style.lineWidthPixels > 0 && ink != fill;
        const auto width = border ? std::max(1., std::round(style.lineWidthPixels * scale)) : 0.;
        if (fill >> 24U) {
            // An opaque border hides the edge of the fill beneath its middle.
            const auto edge = width * .5;
            const auto inside = contour(edge + .5);
            band(contour(edge - .5), clear(fill), inside, fill);
            for (std::size_t i = 2; i < count; ++i) triangle(inside[0], inside[i - 1], inside[i], fill);
        }
        if (border) {
            const auto outer = contour(.5), inner = contour(width - .5);
            band(contour(-.5), clear(ink), outer, ink);
            if (width > 1) band(outer, ink, inner, ink);
            band(inner, ink, contour(width + .5), clear(ink));
        }
    }

    // A stroke's outline follows its middle at this distance. The extra half
    // pixel leaves room for the edge that the shader fades. See chart.vert.
    [[nodiscard]] double penReach() const { return style.lineWidthPixels * 0.5 + 0.5; }

    void penVertex(Point middle, Point across, double side) {
        const auto distance = side * penReach();
        vertex({middle.x + across.x * distance, middle.y + across.y * distance}, tint(style.stroke, style.opacity), -1, 1);
        vertices.back().offsetX = static_cast<float>(distance);
        vertices.back().offsetY = static_cast<float>(style.lineWidthPixels * 0.5);
    }

    // One segment of a stroke. Neighbors share mitred corners, so that a bend
    // has no notch or overlap. Very sharp or short turns get a bevel instead.
    void pen(const std::optional<Point>& previous, Point a, Point b, const std::optional<Point>& next) {
        if (!(tint(style.stroke, style.opacity) >> 24U) || !(style.lineWidthPixels > 0) ||
            !(std::hypot(b.x - a.x, b.y - a.y) > 0)) return;
        const auto normal = [](Point from, Point to) {
            const auto length = std::hypot(to.x - from.x, to.y - from.y);
            return Point{(from.y - to.y) / length, (to.x - from.x) / length};
        };
        const auto across = normal(a, b);
        const auto miter = [&](Point from, Point corner, Point to) -> std::optional<Point> {
            const auto in = normal(from, corner), out = normal(corner, to);
            const auto cosine = in.x * out.x + in.y * out.y;
            if (!(cosine > 0)) return {};
            const auto overshoot = penReach() * std::sqrt(std::max(0., 1 - cosine) / (1 + cosine));
            // The other end of a segment can need as much of its length.
            if (2 * overshoot > std::min(std::hypot(corner.x - from.x, corner.y - from.y),
                                         std::hypot(to.x - corner.x, to.y - corner.y))) return {};
            return Point{(in.x + out.x) / (1 + cosine), (in.y + out.y) / (1 + cosine)};
        };
        const bool turns = next && *next != b;
        const auto first = previous && *previous != a ? miter(*previous, a, b).value_or(across) : across;
        const auto joint = turns ? miter(a, b, *next) : std::nullopt;
        const auto last = joint.value_or(across);
        penVertex(a, first, 1);
        penVertex(a, first, -1);
        penVertex(b, last, 1);
        penVertex(b, last, 1);
        penVertex(a, first, -1);
        penVertex(b, last, -1);
        if (!turns || joint) return;
        // Fill the open side of the turn.
        const auto out = normal(b, *next);
        const auto side = across.x * out.y - across.y * out.x > 0 ? -1. : 1.;
        penVertex(b, {}, 0);
        penVertex(b, across, side);
        penVertex(b, out, side);
    }

    // The points before and after belong to neighbors that continue this path.
    void strokeGeographic(std::span<const Point> points, bool closed = false, const Point* before = nullptr,
                          const Point* after = nullptr) {
        if (points.size() < 2) return;
        const auto first = projected(points.front());
        auto last = first;
        // Keep all turns on safety-critical paths. At display scale a recorded
        // track can omit vertices closer than a fraction of a logical pixel.
        const double step = !closed && !policy.safetyCritical && points.size() > 128 ? 0.4 : 0;
        std::optional<Point> previous, start;
        if (before) previous = projected(*before);
        if (closed) {
            const auto end = std::ranges::find_if(points.rbegin(), points.rend(), [&](Point p) { return p != points.front(); });
            if (end != points.rend()) previous = projected(*end);
        }
        // Each segment waits for the next one, which shapes the corner between them.
        const auto advance = [&](Point next) {
            if (next == last) return;
            if (start) pen(previous, *start, last, next);
            if (start) previous = start;
            start = last;
            last = next;
        };
        std::optional<Point> second;
        for (std::size_t i = 1; i < points.size(); ++i) {
            const auto next = projected(points[i]);
            const auto dx = next.x - last.x, dy = next.y - last.y;
            if (i + 1 == points.size() || dx * dx + dy * dy > step * step) {
                advance(next);
                if (!second && start) second = next;
            }
        }
        if (closed) advance(first);
        if (start) pen(previous, *start, last, closed ? second : after ? std::optional{projected(*after)} : std::nullopt);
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

    void symbol(OverlayGlyph glyph, Point anchor, Point forward) {
        const auto center = projected(anchor);
        // Bearing follows chart rotation and tilt, while the artwork stays a fixed logical size.
        const auto next = coordinates.screenAtProjected({forward.x + worldShift, forward.y});
        const auto flat = coordinates.screenAtProjected({anchor.x + worldShift, anchor.y});
        const auto angle = std::atan2(next.x - flat.x, flat.y - next.y);
        const auto cosine = std::cos(angle), sine = std::sin(angle);
        const auto point = [&](double x, double y) {
            const double scale = style.sizePixels * 0.5;
            return Point{center.x + (x * cosine - y * sine) * scale,
                         center.y + (x * sine + y * cosine) * scale};
        };
        const auto fill = tint(style.fill >> 24U ? style.fill : style.stroke, style.opacity);
        switch (glyph) {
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

    void raster(const std::array<Point, 4>& projectedCorners) {
        const auto ink = tint(color(255, 255, 255), style.opacity);
        std::array<Point, 4> corners;
        for (std::size_t i = 0; i < corners.size(); ++i) corners[i] = projected(projectedCorners[i]);
        for (const std::size_t i : {0, 1, 2, 2, 1, 3}) {
            vertex(corners[i], ink, static_cast<float>(i % 2), static_cast<float>(i / 2));
        }
    }

    void screenRaster(Bounds area, std::uint32_t rgba) {
        const auto ink = tint(rgba, style.opacity);
        if (!(ink >> 24U)) return;
        const std::array<Point, 4> corners{{{area.west, area.south}, {area.east, area.south},
                                          {area.west, area.north}, {area.east, area.north}}};
        for (const std::size_t i : {0, 1, 2, 2, 1, 3}) {
            vertex(corners[i], ink, static_cast<float>(i % 2), static_cast<float>(i / 2));
        }
    }

};

std::vector<std::array<Point, 3>> triangulate(const std::vector<std::vector<Point>>& paths) {
    OGRPolygon polygon;
    const auto origin = paths.front().front();
    for (const auto& path : paths) {
        OGRLinearRing boundary;
        for (const auto point : path) boundary.addPoint(point.x - origin.x, point.y - origin.y);
        boundary.closeRings();
        polygon.addRing(&boundary);
    }
    const std::unique_ptr<GEOSContextHandle_HS, decltype(&GEOS_finish_r)> context(GEOS_init_r(), GEOS_finish_r);
    const auto ctx = context.get();
    if (!ctx) return {};
    const auto destroy = [ctx](GEOSGeometry* shape) { GEOSGeom_destroy_r(ctx, shape); };
    using Geometry = std::unique_ptr<GEOSGeometry, decltype(destroy)>;
    Geometry shape(polygon.exportToGEOS(ctx), destroy);
    if (shape && GEOSisValid_r(ctx, shape.get()) != 1) shape.reset(GEOSMakeValid_r(ctx, shape.get()));
    const Geometry mesh(shape ? GEOSConstrainedDelaunayTriangulation_r(ctx, shape.get()) : nullptr, destroy);
    if (!mesh) return {};
    std::vector<std::array<Point, 3>> triangles;
    for (int i = 0, count = GEOSGetNumGeometries_r(ctx, mesh.get()); i < count; ++i) {
        const auto* face = GEOSGetGeometryN_r(ctx, mesh.get(), i);
        const auto* ring = GEOSGetExteriorRing_r(ctx, face);
        const auto* coords = ring ? GEOSGeom_getCoordSeq_r(ctx, ring) : nullptr;
        std::array<Point, 3> triangle;
        bool valid = coords != nullptr;
        for (unsigned j = 0; valid && j < triangle.size(); ++j) {
            auto& point = triangle[j];
            valid = GEOSCoordSeq_getXY_r(ctx, coords, j, &point.x, &point.y) != 0;
            point.x += origin.x;
            point.y += origin.y;
        }
        if (valid) triangles.push_back(triangle);
    }
    return triangles;
}

// Compare inputs to the mesh independently of draw metadata and image pixels.
bool meshGeometryEqual(const OverlayGeometry& left, const OverlayGeometry& right) {
    if (const auto* raster = std::get_if<OverlayRaster>(&left)) {
        const auto* previous = std::get_if<OverlayRaster>(&right);
        return previous && raster->corners == previous->corners;
    }
    return left == right;
}

// Whole framebuffer pixels keep the coverage of text sharp.
Point snapped(Point point, Point pixelsPerLogical) {
    return {std::round(point.x * pixelsPerLogical.x) / pixelsPerLogical.x,
            std::round(point.y * pixelsPerLogical.y) / pixelsPerLogical.y};
}

std::size_t sourceBytes(const OverlayGeometry& geometry) {
    return std::visit([]<class T>(const T& item) -> std::size_t {
        if constexpr (std::is_same_v<T, OverlayScreenPath>) {
            return item.points.capacity() * sizeof(Point);
        } else if constexpr (std::is_same_v<T, OverlayPolyline>) {
            return item.points.capacity() * sizeof(GeoPoint);
        } else if constexpr (std::is_same_v<T, OverlayPolygon>) {
            auto bytes = item.rings.capacity() * sizeof(std::vector<GeoPoint>);
            for (const auto& ring : item.rings) bytes += ring.capacity() * sizeof(GeoPoint);
            return bytes;
        } else if constexpr (std::is_same_v<T, OverlayPaths>) {
            auto bytes = item.paths.capacity() * sizeof(std::vector<GeoPoint>);
            for (const auto& path : item.paths) bytes += path.capacity() * sizeof(GeoPoint);
            return bytes;
        } else if constexpr (std::is_same_v<T, OverlayHighlight>) {
            return item.geographicWkb.capacity();
        } else if constexpr (std::is_same_v<T, OverlayText> || std::is_same_v<T, OverlayAnnotation>) {
            return item.text.capacity();
        }
        return 0;
    }, geometry);
}

Bounds translated(Bounds bounds, Point offset) {
    return {bounds.west + offset.x, bounds.south + offset.y, bounds.east + offset.x, bounds.north + offset.y};
}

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

// Lines and unfilled shapes on the chart leave open what they surround. The box
// of a range ring also holds the rocks inside it, so it must not claim that space.
bool outline(const DynamicOverlay& item) {
    const auto& shape = item.geometry;
    if (std::holds_alternative<OverlayPolyline>(shape) || std::holds_alternative<OverlayPaths>(shape)) return true;
    return !(item.style.fill >> 24U) &&
           (std::holds_alternative<OverlayCircle>(shape) || std::holds_alternative<OverlayPolygon>(shape));
}
} // namespace

std::optional<OverlayScene::Entry> OverlayScene::prepare(DynamicOverlay overlay, const Entry* previous) {
    Entry entry;
    entry.overlay = std::move(overlay);
    const auto& item = entry.overlay;
    const auto& style = item.style;
    require(item.id != 0 && std::isfinite(style.lineWidthPixels) && style.lineWidthPixels >= 0 &&
            std::isfinite(style.sizePixels) && style.sizePixels > 0 && std::isfinite(style.opacity) &&
            style.opacity >= 0 && style.opacity <= 1 && std::isfinite(item.policy.elevationMetres));

    const auto priority = item.policy.safetyCritical ? Priority::criticalOverlay : Priority::visibleChart;
    const auto reserve = [&](ResourceReservation& charge, std::size_t bytes, ResourceKind kind) {
        if (!resources_ || !bytes) return true;
        auto reservation = resources_->tryReserve(kind, bytes, priority);
        if (!reservation) return false;
        charge = std::move(*reservation);
        return true;
    };
    if (!reserve(entry.sourceCharge, sizeof(Entry) + sourceBytes(item.geometry), ResourceKind::overlayGeometry)) {
        return std::nullopt;
    }
    if (const auto* raster = std::get_if<OverlayRaster>(&item.geometry)) {
        const auto& image = raster->image;
        require(image && image->width && image->height && image->rgba.size() % 4 == 0 &&
                static_cast<std::uint64_t>(image->width) * image->height == image->rgba.size() / 4);
        entry.imageCharge = imageCharges_[image.get()].lock();
        if (!entry.imageCharge) {
            auto shared = std::make_shared<ImageCharge>();
            if (!reserve(shared->charge, sizeof(OverlayImage) + image->rgba.capacity(), ResourceKind::overlayRaster)) {
                return std::nullopt;
            }
            shared->image = image;
            entry.imageCharge = shared;
            imageCharges_[image.get()] = std::move(shared);
        }
    }
    // Text is rasterized at its final framebuffer size during projection, when DPI
    // is known. A geographic label keeps its image while it only moves.
    if (const auto* annotation = std::get_if<OverlayAnnotation>(&item.geometry)) {
        require(std::isfinite(annotation->maxWidthPixels) && annotation->maxWidthPixels >= 0);
    } else if (const auto* text = std::get_if<OverlayText>(&item.geometry)) {
        const auto* old = previous ? std::get_if<OverlayText>(&previous->overlay.geometry) : nullptr;
        if (old && old->text == text->text && previous->overlay.style.sizePixels == style.sizePixels) {
            entry.label = previous->label;
        }
    }
    const bool hasFill = style.fill >> 24U;
    const bool unchangedGeometry = previous && (!hasFill || previous->geometry->preparedFill) &&
        meshGeometryEqual(item.geometry, previous->overlay.geometry);
    if (unchangedGeometry) {
        entry.geometry = previous->geometry;
        const auto& old = previous->overlay;
        if (old.style == style && old.policy.depth == item.policy.depth &&
            old.policy.elevationMetres == item.policy.elevationMetres &&
            old.policy.safetyCritical == item.policy.safetyCritical) {
            entry.mesh = previous->mesh;
            entry.meshRevision = previous->meshRevision;
            entry.meshDirty = previous->meshDirty;
        }
        return entry;
    }

    auto prepared = std::make_shared<Geometry>();
    prepared->preparedFill = hasFill;
    if (!reserve(prepared->charge, sizeof(Geometry), ResourceKind::overlayGeometry)) return std::nullopt;
    const auto addPoint = [&](GeoPoint geo, std::optional<double> reference = {}) {
        require(geographic(geo));
        const auto project = toProjected(geo);
        const auto point = reference ? nearestWorldCopy(project, *reference) : project;
        prepared->bounds.include(point);
        return point;
    };
    // Unwrap each path from its preceding vertex and keep polygon holes in the
    // exterior's world copy. Panning can then translate an entire object.
    const auto compilePath = [&](std::span<const GeoPoint> points, std::optional<double> reference = {}) {
        if (!prepared->charge.tryGrow(points.size() * sizeof(Point), priority)) {
            throw ResourcePressure("Projected overlay path");
        }
        std::vector<Point> path;
        path.reserve(points.size());
        for (const auto geo : points) {
            const auto point = addPoint(geo, reference);
            path.push_back(point);
            reference = point.x;
        }
        return path;
    };
    const auto addShape = [&](Shape shape) {
        Bounds bounds;
        std::visit([&]<class T>(const T& part) {
            if constexpr (std::is_same_v<T, Point>) bounds.include(part);
            else if constexpr (std::is_same_v<T, std::vector<Point>>) {
                for (const auto point : part) bounds.include(point);
            } else {
                for (const auto& ring : part.paths) {
                    for (const auto point : ring) bounds.include(point);
                }
            }
        }, shape);
        prepared->shapes.push_back({std::move(shape), bounds});
    };
    const auto compileShape = [&]<class T>(const T& geometry) {
        if constexpr (std::is_same_v<T, OverlayPoint>) {
            addShape(addPoint(geometry.position));
        } else if constexpr (std::is_same_v<T, OverlayPolyline>) {
            require(geometry.points.size() >= 2);
            addShape(compilePath(geometry.points));
        } else {
            require(!geometry.rings.empty() && geometry.rings.front().size() >= 3);
            Polygon polygon;
            const auto reference = toProjected(geometry.rings.front().front()).x;
            for (const auto& ring : geometry.rings) {
                require(ring.size() >= 3);
                polygon.paths.push_back(compilePath(ring, reference));
            }
            if (hasFill) polygon.triangles = triangulate(polygon.paths);
            addShape(std::move(polygon));
        }
    };
    const auto compile = [&]<class T>(const T& geometry) {
        if constexpr (std::is_same_v<T, OverlaySymbol>) {
            require(std::isfinite(geometry.bearingDegrees));
            prepared->anchor = addPoint(geometry.position);
            prepared->forward = nearestWorldCopy(toProjected(geodesicDirect(geometry.position, geometry.bearingDegrees, 100)),
                                                 prepared->anchor.x);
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
            if (std::abs(geometry.sweepDegrees) == 360) compileShape(OverlayPolygon{{std::move(path.points)}});
            else compileShape(path);
        } else if constexpr (std::is_same_v<T, OverlayText>) {
            require(finite(geometry.offsetPixels));
            prepared->anchor = addPoint(geometry.position);
        } else if constexpr (std::is_same_v<T, OverlayAnnotation>) {
            require(finite(geometry.position));
        } else if constexpr (std::is_same_v<T, OverlayScreenPath>) {
            require(geometry.points.size() >= (geometry.closed ? 3 : 2));
            for (const auto point : geometry.points) require(finite(point));
            require(std::isfinite(geometry.cornerRadius) && geometry.cornerRadius >= 0);
            require(std::isfinite(geometry.cornerMark) && geometry.cornerMark >= 0);
            const bool rounded = roundedBox(item.geometry);
            if (rounded) {
                const auto& p = geometry.points;
                require(geometry.closed && p.size() == 4);
                require((p[0].y == p[1].y && p[1].x == p[2].x && p[2].y == p[3].y && p[3].x == p[0].x) ||
                        (p[0].x == p[1].x && p[1].y == p[2].y && p[2].x == p[3].x && p[3].y == p[0].y));
            }
            if (!prepared->charge.tryGrow(geometry.points.size() * sizeof(Point), priority)) {
                throw ResourcePressure("Screen overlay path");
            }
            if (geometry.closed) {
                Polygon polygon;
                polygon.paths.push_back(geometry.points);
                if (hasFill && !rounded) polygon.triangles = triangulate(polygon.paths);
                addShape(std::move(polygon));
            } else addShape(geometry.points);
        } else if constexpr (std::is_same_v<T, OverlayRaster>) {
            prepared->anchor = addPoint(geometry.corners.front());
            for (std::size_t i = 0; i < geometry.corners.size(); ++i) {
                prepared->corners[i] = addPoint(geometry.corners[i], prepared->anchor.x);
            }
        } else if constexpr (std::is_same_v<T, OverlayPaths>) {
            for (const auto& path : geometry.paths) {
                require(!path.empty());
                if (path.size() == 1) addShape(addPoint(path.front()));
                else addShape(compilePath(path));
            }
        } else if constexpr (std::is_same_v<T, OverlayHighlight>) {
            OGRGeometry* geometryRaw{};
            const auto status = OGRGeometryFactory::createFromWkb(geometry.geographicWkb.data(), nullptr,
                &geometryRaw, geometry.geographicWkb.size(), wkbVariantIso);
            const std::unique_ptr<OGRGeometry, decltype(&OGRGeometryFactory::destroyGeometry)> shape(
                geometryRaw, OGRGeometryFactory::destroyGeometry);
            require(status == OGRERR_NONE && shape);
            std::vector<GeographicShape> shapes;
            appendShapes(*shape, shapes);
            for (const auto& part : shapes) std::visit(compileShape, part);
        } else {
            compileShape(geometry);
        }
    };
    try {
        std::visit(compile, item.geometry);
    } catch (const ResourcePressure&) {
        return std::nullopt;
    }
    std::size_t bytes = sizeof(Geometry) + prepared->shapes.capacity() * sizeof(Component);
    for (const auto& shape : prepared->shapes) {
        if (const auto* path = std::get_if<std::vector<Point>>(&shape.shape)) {
            bytes += path->capacity() * sizeof(Point);
        } else if (const auto* polygon = std::get_if<Polygon>(&shape.shape)) {
            bytes += polygon->triangles.capacity() * sizeof(std::array<Point, 3>);
            bytes += polygon->paths.capacity() * sizeof(std::vector<Point>);
            for (const auto& ring : polygon->paths) bytes += ring.capacity() * sizeof(Point);
        }
    }
    if (!prepared->charge.tryGrow(bytes - std::min(bytes, prepared->charge.bytes()), priority)) return std::nullopt;
    entry.geometry = std::move(prepared);
    return entry;
}

void OverlayScene::release(std::uint32_t first, std::uint32_t capacity) {
    if (!capacity) return;
    auto next = freeVertices_.lower_bound(first);
    if (next != freeVertices_.begin()) {
        const auto previous = std::prev(next);
        if (previous->first + previous->second == first) {
            first = previous->first;
            capacity += previous->second;
            freeVertices_.erase(previous);
        }
    }
    if (next != freeVertices_.end() && first + capacity == next->first) {
        capacity += next->second;
        freeVertices_.erase(next);
    }
    if (first + capacity == vertexCapacity_) vertexCapacity_ = first;
    else freeVertices_.emplace(first, capacity);
}

void OverlayScene::allocate(Entry& entry, std::uint32_t count) {
    if (count <= entry.capacity) return;
    release(entry.first, entry.capacity);
    const auto block = std::ranges::find_if(freeVertices_, [count](const auto& spare) { return spare.second >= count; });
    if (block == freeVertices_.end()) {
        if (count > std::numeric_limits<std::uint32_t>::max() - vertexCapacity_) {
            throw std::runtime_error("Overlay scene exceeds Vulkan's vertex count limit");
        }
        entry.first = vertexCapacity_;
        vertexCapacity_ += count;
    } else {
        entry.first = block->first;
        if (block->second != count) freeVertices_.emplace(block->first + count, block->second - count);
        freeVertices_.erase(block);
    }
    entry.capacity = count;
    entry.meshRevision = ++nextRevision_;
}

OverlayBatchResult OverlayScene::apply(OverlayBatch batch) {
    OverlayBatchResult report;
    std::map<OverlayId, std::optional<Entry>> staged;
    for (auto& overlay : batch.upsert) {
        const auto id = overlay.id;
        const auto previous = entries_.find(id);
        staged.insert_or_assign(id, prepare(std::move(overlay), previous == entries_.end() ? nullptr : &previous->second));
    }
    for (const auto id : batch.remove) {
        const auto previous = entries_.find(id);
        if (previous != entries_.end()) {
            release(previous->second.first, previous->second.capacity);
            entries_.erase(previous);
            orderDirty_ = true;
        }
        rejected_.erase(id);
    }
    for (auto& [id, next] : staged) {
        if (!next) {
            rejected_.insert(id);
            report.rejected.push_back(id);
            continue;
        }
        rejected_.erase(id);
        const auto previous = entries_.find(id);
        if (previous == entries_.end()) {
            // An ID can be removed and upserted in the same batch.
            next->mesh.reset();
            next->meshDirty = true;
            entries_.emplace(id, std::move(*next));
            orderDirty_ = true;
        } else {
            const auto& oldPolicy = previous->second.overlay.policy;
            const auto& newPolicy = next->overlay.policy;
            orderDirty_ |= std::tie(oldPolicy.safetyCritical, oldPolicy.priority, oldPolicy.zOrder) !=
                           std::tie(newPolicy.safetyCritical, newPolicy.priority, newPolicy.zOrder);
            next->first = previous->second.first;
            next->capacity = previous->second.capacity;
            previous->second = std::move(*next);
        }
    }
    std::erase_if(imageCharges_, [](const auto& item) { return item.second.expired(); });
    return report;
}

std::unordered_set<const OverlayImage*> OverlayScene::images() const {
    std::unordered_set<const OverlayImage*> result;
    for (const auto& [id, entry] : entries_) {
        if (entry.imageCharge) result.insert(entry.imageCharge->image.get());
        if (const auto* mask = entry.mesh ? entry.mesh->mask() : nullptr) result.insert(mask->image.get());
    }
    return result;
}

void OverlayScene::rebuild(Entry& entry, const ChartCoordinates& coordinates, View view, Point size,
                           const TerrainProjector& projectTerrain) {
    const auto& item = entry.overlay;
    const auto& geometry = *entry.geometry;
    const bool screenPath = std::holds_alternative<OverlayScreenPath>(item.geometry);
    const auto* annotation = std::get_if<OverlayAnnotation>(&item.geometry);
    const bool rounded = roundedBox(item.geometry);
    const bool screenStroke = screenPath && !rounded && !(item.style.fill >> 24U);
    bool screenShape = screenPath && !rounded && !screenStroke &&
        needsShapeCoverage(std::get<OverlayScreenPath>(item.geometry));
    const auto anchor = geometry.bounds.valid() ? geometry.bounds.center() : view.center;
    const auto shift = nearestWorldCopy(anchor, view.center.x).x - anchor.x;
    // The previous presentation may still own this mesh for picking.
    // Build a replacement for the next presentation.
    entry.mesh.reset();
    auto mesh = std::make_shared<Mesh>();
    if (resources_) {
        const auto priority = item.policy.safetyCritical ? Priority::criticalOverlay : Priority::visibleChart;
        auto charge = resources_->tryReserve(ResourceKind::overlayGeometry, sizeof(Mesh), priority);
        if (!charge) return;
        mesh->charge = std::move(*charge);
    }
    OverlayPaint paint{coordinates, item.style, item.policy, projectTerrain, shift, mesh->vertices, mesh->charge, {}};
    try {
        const auto priority = item.policy.safetyCritical ? Priority::criticalOverlay : Priority::visibleChart;
        const auto pixelsPerLogical = coordinates.logicalToFramebuffer({1, 1});
        if (annotation) {
            mesh->screenRaster = rasterizeScreenText(*annotation, item.style.sizePixels, pixelsPerLogical,
                                                     resources_.get(), priority);
        } else if (screenStroke) {
            mesh->screenRaster = rasterizeScreenStroke(std::get<OverlayScreenPath>(item.geometry),
                item.style.lineWidthPixels, pixelsPerLogical, resources_.get(), priority);
        } else if (screenShape) {
            try {
                mesh->screenRaster = rasterizeScreenShape(std::get<OverlayScreenPath>(item.geometry),
                    item.style, pixelsPerLogical, resources_.get(), priority);
            } catch (const ResourcePressure&) {
                screenShape = false; // Plain triangles need no image memory.
            }
        }
        if (mesh->screenRaster && mesh->screenRaster->image) {
            paint.screenRaster(mesh->screenRaster->bounds, screenShape ? color(255, 255, 255) : item.style.stroke);
        }
        if (rounded) {
            const auto& path = std::get<OverlayScreenPath>(item.geometry);
            for (const auto& shape : geometry.shapes) {
                paint.roundedBox(shape.bounds, path.cornerRadius, path.cornerMark, pixelsPerLogical);
            }
        } else if (!screenStroke && !screenShape) for (std::size_t i = 0; i < geometry.shapes.size(); ++i) {
            const auto& shape = geometry.shapes[i];
            const auto worldShift = [&](Bounds bounds) {
                const auto centre = bounds.center();
                return nearestWorldCopy(centre, view.center.x).x - centre.x;
            };
            paint.worldShift = worldShift(shape.bounds);
            if (!screenPath && geometry.shapes.size() > 1 && item.policy.depth == OverlayDepth::seaLevel) {
                Bounds pixels;
                for (const auto x : {shape.bounds.west, shape.bounds.east}) {
                    for (const auto y : {shape.bounds.south, shape.bounds.north}) {
                        pixels.include(paint.projected({x, y}));
                    }
                }
                const auto margin = item.style.sizePixels + item.style.lineWidthPixels;
                if (!pixels.intersects({-margin, -margin, size.x + margin, size.y + margin})) continue;
            }
            std::visit([&]<class T>(const T& part) {
                if constexpr (std::is_same_v<T, Point>) {
                    paint.dot(paint.projected(part));
                } else if constexpr (std::is_same_v<T, std::vector<Point>>) {
                    if (screenPath) {
                        paint.stroke(part);
                        return;
                    }
                    // A long path can arrive in pieces, each with its own world copy.
                    // Pieces in the same copy join at their shared end.
                    const auto line = [&](std::size_t index) -> std::span<const Point> {
                        if (index >= geometry.shapes.size()) return {};
                        const auto& other = geometry.shapes[index];
                        const auto* points = std::get_if<std::vector<Point>>(&other.shape);
                        if (!points || std::abs(worldShift(other.bounds) - paint.worldShift) > 1) return {};
                        return *points;
                    };
                    // The nearest point that differs from the shared end.
                    const auto continuation = [](auto points, Point end) -> const Point* {
                        if (points.empty() || points.front() != end) return nullptr;
                        const auto next = std::ranges::find_if(points, [&](Point point) { return point != end; });
                        return next == points.end() ? nullptr : &*next;
                    };
                    paint.strokeGeographic(part, false, continuation(line(i - 1) | std::views::reverse, part.front()),
                                           continuation(line(i + 1), part.back()));
                } else {
                    const auto ink = tint(item.style.fill, item.style.opacity);
                    if (ink >> 24U) {
                        for (const auto& triangle : part.triangles) {
                            if (screenPath) paint.triangle(triangle[0], triangle[1], triangle[2], ink);
                            else paint.triangle(paint.projected(triangle[0]), paint.projected(triangle[1]),
                                                paint.projected(triangle[2]), ink);
                        }
                    }
                    for (const auto& path : part.paths) {
                        if (screenPath) paint.stroke(path, true);
                        else paint.strokeGeographic(path, true);
                    }
                }
            }, shape.shape);
        }
        paint.worldShift = shift;
        std::visit([&]<class T>(const T& part) {
            if constexpr (std::is_same_v<T, OverlaySymbol>) {
                paint.symbol(part.glyph, geometry.anchor, geometry.forward);
            } else if constexpr (std::is_same_v<T, OverlayText>) {
                if (!entry.label || entry.label->pixelsPerLogical != pixelsPerLogical) {
                    entry.label = std::make_shared<Label>(Label{
                        rasterizeScreenText({.text = part.text}, item.style.sizePixels, pixelsPerLogical,
                                            resources_.get(), priority), pixelsPerLogical});
                }
                mesh->label = entry.label;
                auto center = paint.projected(geometry.anchor);
                center.x += part.offsetPixels.x;
                center.y += part.offsetPixels.y;
                if (const auto& raster = entry.label->raster; raster.image)
                    paint.screenRaster(translated(raster.bounds, snapped(center, pixelsPerLogical)), item.style.stroke);
            } else if constexpr (std::is_same_v<T, OverlayRaster>) {
                paint.raster(geometry.corners);
            }
        }, item.geometry);
    } catch (const ResourcePressure&) {
        return;
    }
    if (mesh->vertices.size() > std::numeric_limits<std::uint32_t>::max()) {
        throw std::runtime_error("Overlay object exceeds Vulkan's vertex count limit");
    }
    mesh->bounds = paint.bounds;
    ++rebuiltMeshes_;
    rebuiltVertices_ += mesh->vertices.size();
    entry.mesh = std::move(mesh);
    entry.meshRevision = ++nextRevision_;
    entry.meshDirty = false;
}

bool OverlayScene::hasTerrainOverlays() const {
    return std::ranges::any_of(entries_, [](const auto& item) {
        const auto& overlay = item.second.overlay;
        return overlay.policy.visible && overlay.style.opacity > 0 && overlay.policy.depth == OverlayDepth::terrain &&
            !std::holds_alternative<OverlayAnnotation>(overlay.geometry) &&
            !std::holds_alternative<OverlayScreenPath>(overlay.geometry);
    });
}

void OverlayScene::project(const ChartCoordinates& coordinates, View view, Point size,
                           std::span<const Bounds> occupied, std::uint64_t terrainRevision,
                           const TerrainProjector& projectTerrain) {
    draws_.clear();
    presentationPending_ = true;
    drawnMeshes_.clear();
    drawnImages_.clear();
    reserved_.clear();
    resourceLimited_.clear();
    projectionPending_ = false;
    if (entries_.empty()) return;

    if (orderDirty_) {
        candidates_.clear();
        for (auto& [id, entry] : entries_) candidates_.push_back(&entry);
        std::ranges::sort(candidates_, {}, [](const Entry* entry) {
            const auto& e = entry->overlay;
            return std::tuple{e.policy.safetyCritical, e.policy.priority, e.policy.zOrder, e.id};
        });
        orderDirty_ = false;
    }
    const auto referenceAtScreen = referenceView_ ?
        coordinates.screenAtProjected(nearestWorldCopy(referenceView_->center, view.center.x)) : Point{};
    const bool resetReference = !referenceView_ || size_ != size || referenceView_->metersPerPixel != view.metersPerPixel ||
        referenceView_->rotation != view.rotation || referenceView_->tilt != view.tilt ||
        std::abs(referenceAtScreen.x - size.x * 0.5) > size.x * 4 ||
        std::abs(referenceAtScreen.y - size.y * 0.5) > size.y * 4;
    if (resetReference) referenceView_ = view;
    const auto pixelsPerLogical = coordinates.logicalToFramebuffer({1, 1});
    const bool dpiChanged = pixelsPerLogical_ != pixelsPerLogical;
    const ChartCoordinates reference(*referenceView_, size, coordinates.logicalToFramebuffer(size));
    const Bounds screen{0, 0, size.x, size.y};
    ScreenLayout layout(screen, occupied);
    for (auto it = candidates_.rbegin(); it != candidates_.rend(); ++it) {
        auto& entry = **it;
        const auto& item = entry.overlay;
        const auto& policy = item.policy;
        const bool geographic = !std::holds_alternative<OverlayAnnotation>(item.geometry) &&
                                !std::holds_alternative<OverlayScreenPath>(item.geometry);
        if (dpiChanged && dependsOnPixelScale(item)) entry.meshDirty = true;
        // A multipart highlight can use a different world copy for each
        // component. Only one shared translation is possible per draw.
        const bool canTranslate = geographic && policy.depth == OverlayDepth::seaLevel &&
                                  entry.geometry->shapes.size() <= 1;
        const bool reliefChanged = policy.depth == OverlayDepth::terrain && terrainRevision_ != terrainRevision;
        if (geographic && (canTranslate ? resetReference : view_ != view || size_ != size ||
                           reliefChanged)) {
            entry.meshDirty = true;
        }
        if (!policy.visible || item.style.opacity == 0) {
            release(entry.first, entry.capacity);
            entry.capacity = 0;
            continue;
        }

        const auto bounds = entry.geometry->bounds;
        const auto anchor = bounds.valid() ? bounds.center() : view.center;
        const auto current = nearestWorldCopy(anchor, view.center.x);
        // Cull off-screen planar geometry before tessellating it. Labels and
        // terrain placement need their resulting screen bounds.
        if (canTranslate && bounds.valid() && !std::holds_alternative<OverlayText>(item.geometry)) {
            const auto shift = current.x - anchor.x;
            Bounds pixels;
            for (const auto x : {bounds.west, bounds.east}) {
                for (const auto y : {bounds.south, bounds.north}) pixels.include(coordinates.screenAtProjected({x + shift, y}));
            }
            const auto margin = item.style.sizePixels + item.style.lineWidthPixels;
            if (!pixels.intersects({-margin, -margin, size.x + margin, size.y + margin})) continue;
        }
        if (entry.meshDirty) {
            rebuild(entry, canTranslate ? reference : coordinates, canTranslate ? *referenceView_ : view,
                    size, projectTerrain);
            if (!entry.mesh) {
                resourceLimited_.push_back(item.id);
                projectionPending_ = true;
                continue;
            }
        }
        if (entry.mesh->vertices.empty()) continue;

        Point offset;
        if (canTranslate && !resetReference) {
            const auto previous = nearestWorldCopy(anchor, referenceView_->center.x);
            const auto worlds = std::round((current.x - previous.x) / worldWidth);
            const auto origin = coordinates.screenAtProjected(
                {referenceView_->center.x + worlds * worldWidth, referenceView_->center.y});
            offset = {origin.x - size.x * 0.5, origin.y - size.y * 0.5};
        }
        const auto* mask = entry.mesh->mask();
        if (entry.mesh->label) offset = snapped(offset, pixelsPerLogical);
        const auto placed = translated(entry.mesh->bounds, offset);
        const bool reserve = policy.collision == OverlayCollision::reserve ||
                             (policy.safetyCritical && !outline(item));
        const bool avoid = !reserve && !policy.safetyCritical && policy.collision == OverlayCollision::avoid;
        if (!placed.intersects(screen) || ((reserve || avoid) && !layout.place(placed, false, reserve))) continue;
        if (reserve || avoid) reserved_.push_back(placed);
        drawnMeshes_.push_back(entry.mesh);
        if (entry.imageCharge) drawnImages_.push_back(entry.imageCharge);
        draws_.push_back({item.id, placed, offset, entry.first,
                          static_cast<std::uint32_t>(entry.mesh->vertices.size()), entry.meshRevision,
                          policy.zOrder, policy.priority, policy.safetyCritical, policy.pickable,
                          mask ? mask->image : entry.imageCharge ? entry.imageCharge->image : nullptr,
                          entry.mesh->vertices, mask != nullptr});
    }
    std::ranges::sort(draws_, {}, [](const OverlayDraw& draw) {
        return std::tuple{draw.safetyCritical, draw.zOrder, draw.priority, draw.id};
    });
    // Allocate newly visible slots in paint order so contiguous equal-state
    // objects can share a Vulkan draw. Existing slots remain where they are.
    for (auto& draw : draws_) {
        auto& entry = entries_.at(draw.id);
        allocate(entry, draw.vertexCount);
        draw.firstVertex = entry.first;
        draw.meshRevision = entry.meshRevision;
    }
    view_ = view;
    size_ = size;
    pixelsPerLogical_ = pixelsPerLogical;
    terrainRevision_ = terrainRevision;
}

namespace {
double coverageDistance(const OverlayDraw& draw, Point point, double tolerance) {
    const auto& image = *draw.image;
    const auto stepX = (draw.bounds.east - draw.bounds.west) / image.width;
    const auto stepY = (draw.bounds.north - draw.bounds.south) / image.height;
    if (!(stepX > 0 && stepY > 0) || !std::isfinite(stepX) || !std::isfinite(stepY)) {
        return std::numeric_limits<double>::infinity();
    }
    // Bounds already include the draw's translation. Consider only texels
    // whose logical rectangles can meet the tolerance window. Include both
    // neighbors when the point lies exactly on a texel boundary.
    const auto first = [](double position, std::uint32_t size) {
        return static_cast<std::uint32_t>(std::clamp(std::ceil(position) - 1, 0., static_cast<double>(size - 1)));
    };
    const auto last = [](double position, std::uint32_t size) {
        return static_cast<std::uint32_t>(std::clamp(std::floor(position), 0., static_cast<double>(size - 1)));
    };
    const auto x0 = first((point.x - tolerance - draw.bounds.west) / stepX, image.width);
    const auto y0 = first((point.y - tolerance - draw.bounds.south) / stepY, image.height);
    const auto x1 = last((point.x + tolerance - draw.bounds.west) / stepX, image.width);
    const auto y1 = last((point.y + tolerance - draw.bounds.south) / stepY, image.height);
    auto distance = std::numeric_limits<double>::infinity();
    for (auto y = y0; y <= y1; ++y) {
        const auto top = draw.bounds.south + y * stepY;
        const auto dy = std::max({top - point.y, 0., point.y - (top + stepY)});
        for (auto x = x0; x <= x1; ++x) {
            if (image.rgba[(static_cast<std::size_t>(y) * image.width + x) * 4 + 3] == 0) continue;
            const auto left = draw.bounds.west + x * stepX;
            const auto dx = std::max({left - point.x, 0., point.x - (left + stepX)});
            distance = std::min(distance, std::hypot(dx, dy));
            if (distance == 0) return 0;
        }
    }
    return distance;
}

std::vector<OverlayHit> pickOverlayDraws(std::span<const OverlayDraw> draws, Point point, double tolerance) {
    if (!finite(point) || !(tolerance >= 0 && std::isfinite(tolerance))) return {};
    std::vector<OverlayHit> hits;
    for (auto it = draws.rbegin(); it != draws.rend(); ++it) {
        const auto& draw = *it;
        if (!draw.pickable || !close(draw.bounds, point, tolerance)) continue;
        auto distance = std::numeric_limits<double>::infinity();
        if (draw.coverageMask && draw.image) {
            distance = coverageDistance(draw, point, tolerance);
        } else {
            const Point local{point.x - draw.translation.x, point.y - draw.translation.y};
            for (std::size_t i = 0; i < draw.vertices.size(); i += 3) {
                distance = std::min(distance, triangleDistance(std::span<const Vertex, 3>(draw.vertices.data() + i, 3), local));
                if (distance == 0) break;
            }
        }
        if (distance <= tolerance) hits.push_back({draw.id, distance});
    }
    return hits;
}

} // namespace

void OverlayScene::present() {
    if (!presentationPending_) return;
    presentedMeshes_ = drawnMeshes_;
    presentedImages_ = drawnImages_;
    presentedDraws_ = draws_;
    presentationPending_ = false;
}

std::vector<OverlayHit> OverlayScene::pickPresented(Point point, double tolerance) const {
    return pickOverlayDraws(presentedDraws_, point, tolerance);
}

} // namespace chart
