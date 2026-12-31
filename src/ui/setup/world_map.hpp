#pragma once
#include <chart_api/chart/tools/pack_controls.hpp>
#include "../../app/setup/cart.hpp"
#include <chart_api/chart/coordinates.hpp>
#include <cmath>
#include <numbers>

namespace chart::app::setup {
inline constexpr short worldLand[] = {
#include "../world_overview.inc"
};

// Longitudes may pass 180 degrees where a region crosses the date line.
struct MapExtent {
    double west{}, south{}, east{}, north{};
};

// A small Mercator map. Charts keep their familiar shape at any latitude.
class WorldMap {
    Bounds area;
    double scale{}, x0{}, y0{};

    static double latitude(double degrees) {
        const double angle = std::clamp(degrees, -84., 84.) * std::numbers::pi / 180;
        return std::log(std::tan(std::numbers::pi / 4 + angle / 2)) * 180 / std::numbers::pi;
    }

    // Overlays have no clipping of their own.
    std::vector<Point> clip(std::vector<Point> shape) const {
        for (int side = 0; side < 4 && !shape.empty(); ++side) {
            const double edge = std::array{area.west, area.east, area.south, area.north}[side];
            const bool vertical = side < 2, least = side % 2 == 0;
            auto inside = [&](Point p) { return least == ((vertical ? p.x : p.y) >= edge); };
            std::vector<Point> result;
            auto a = shape.back();
            for (auto b : shape) {
                if (inside(a) != inside(b)) {
                    const double t = vertical ? (edge - a.x) / (b.x - a.x) : (edge - a.y) / (b.y - a.y);
                    result.push_back({a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t});
                }
                if (inside(b))
                    result.push_back(b);
                a = b;
            }
            shape = std::move(result);
        }
        return shape;
    }

    // Project one outline into each world copy that is in view. Drop detail finer than a pixel.
    template <class Count, class At, class Draw> void outline(Count count, At vertex, Draw draw) const {
        for (int copy : {-360, 0, 360}) {
            std::vector<Point> shape;
            Bounds extent;
            for (int i = 0; i < int(count); ++i) {
                auto [longitude, degrees] = vertex(i);
                const auto p = at(longitude + copy, degrees);
                if (shape.empty() || std::hypot(p.x - shape.back().x, p.y - shape.back().y) >= 1.2) {
                    shape.push_back(p);
                    extent.include(p);
                }
            }
            if (shape.size() < 3 || !extent.intersects(area))
                continue;
            shape = clip(std::move(shape));
            if (shape.size() >= 3)
                draw(std::move(shape));
        }
    }

  public:
    WorldMap(Bounds place, MapExtent view) : area(place) {
        const double south = latitude(view.south), north = latitude(view.north);
        // Show the whole extent, unless that leaves an empty band around the world.
        const double whole = std::min((area.east - area.west) / (view.east - view.west),
                                      (area.north - area.south) / (north - south));
        scale = std::max({whole, (area.east - area.west) / 360, (area.north - area.south) / 300});
        x0 = area.center().x - (view.west + view.east) / 2 * scale;
        y0 = area.center().y + (south + north) / 2 * scale;
    }

    Point at(double longitude, double degrees) const { return {x0 + longitude * scale, y0 - latitude(degrees) * scale}; }

    // The world copy of a place that falls in this view.
    std::optional<Point> visible(double longitude, double degrees, double margin = 0) const {
        for (int copy : {0, -360, 360}) {
            const auto p = at(longitude + copy, degrees);
            if (p.x >= area.west + margin && p.x <= area.east - margin && p.y >= area.south + margin &&
                p.y <= area.north - margin)
                return p;
        }
        return {};
    }

    GeoPoint position(Point p) const {
        double longitude = std::remainder((p.x - x0) / scale, 360.);
        const double y = (y0 - p.y) / scale * std::numbers::pi / 180;
        return {longitude, (2 * std::atan(std::exp(y)) - std::numbers::pi / 2) * 180 / std::numbers::pi};
    }

    void land(PackControls &ui) const {
        ui.paint.box(area, {0, ui.sea, 0}, 2);
        for (auto it = std::begin(worldLand); it != std::end(worldLand);) {
            const int count = *it++, vertices = std::abs(count);
            const auto first = it;
            it += vertices * 2;
            outline(vertices, [&](int i) { return std::pair(first[i * 2] / 10., first[i * 2 + 1] / 10.); },
                    [&](auto shape) { ui.shape(std::move(shape), count > 0 ? ui.land : ui.sea, 3); });
        }
    }

    void coverage(PackControls &ui, const api::PackInfo &pack, unsigned tint, unsigned alpha, double width) const {
        auto draw = [&](auto shape) { ui.shape(std::move(shape), widgets::withAlpha(tint, alpha), 4, tint, width); };
        for (const auto &polygon : pack.coverage)
            if (!polygon.empty())
                outline(polygon.front().size(),
                        [&](int i) { return std::pair(polygon.front()[i].x, polygon.front()[i].y); }, draw);
        if (!pack.coverage.empty())
            return;
        for (const auto &b : pack.bounds) {
            const double east = b.east < b.west ? b.east + 360 : b.east;
            const std::pair<double, double> corners[]{{b.west, b.south}, {east, b.south}, {east, b.north}, {b.west, b.north}};
            outline(4, [&](int i) { return corners[i]; }, draw);
        }
    }

    // The middle of the largest part of a chart, kept inside the frame.
    Point marker(const api::PackInfo &pack, double margin) const {
        double best = -1;
        Point result = area.center();
        auto consider = [&](double west, double south, double east, double north) {
            const double size = (east - west) * (north - south);
            if (size <= best)
                return;
            best = size;
            const double middle = (west + east) / 2, degrees = (south + north) / 2;
            result = visible(middle, degrees).value_or(at(middle, degrees));
        };
        for (const auto &polygon : pack.coverage) {
            if (polygon.empty() || polygon.front().empty())
                continue;
            Bounds b;
            for (auto p : polygon.front())
                b.include({p.x, p.y});
            consider(b.west, b.south, b.east, b.north);
        }
        if (best < 0)
            for (const auto &b : pack.bounds)
                consider(b.west, b.south, b.east < b.west ? b.east + 360 : b.east, b.north);
        return {std::clamp(result.x, area.west + margin, area.east - margin),
                std::clamp(result.y, area.south + margin, area.north - margin)};
    }
};

// Frame the waters that a boat would sail there, not every outlying island.
inline MapExtent regionExtent(const std::string &key, const std::vector<const api::PackInfo *> &packs) {
    static const std::map<std::string, MapExtent> known{
        {"World", {-180, -58, 180, 76}},       {"North America", {-180, 8, -45, 74}},
        {"South America", {-95, -58, -20, 16}}, {"Europe", {-30, 28, 50, 72}},
        {"Japan", {118, 20, 158, 50}},          {"Australia", {100, -50, 180, 0}}};
    if (auto it = known.find(key); it != known.end())
        return it->second;
    MapExtent extent{180, 84, -180, -84};
    auto include = [&](double west, double south, double east, double north) {
        extent.west = std::min(extent.west, west);
        extent.south = std::min(extent.south, south);
        extent.east = std::max(extent.east, east < west ? east + 360 : east);
        extent.north = std::max(extent.north, north);
    };
    for (auto pack : packs) {
        for (const auto &b : pack->bounds)
            include(b.west, b.south, b.east, b.north);
        if (pack->bounds.empty())
            for (const auto &polygon : pack->coverage)
                for (const auto &ring : polygon)
                    for (auto p : ring)
                        include(p.x, p.y, p.x, p.y);
    }
    if (extent.east <= extent.west || extent.north <= extent.south)
        return known.at("World");
    // Leave some surroundings, so that a small chart can be recognized.
    const double x = std::max(4., (extent.east - extent.west) * .2), y = std::max(3., (extent.north - extent.south) * .2);
    return {extent.west - x, std::max(-80., extent.south - y), extent.east + x, std::min(82., extent.north + y)};
}
} // namespace chart::app::setup
