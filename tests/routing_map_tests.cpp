// Copyright (c) 2026 Mikhail Grushinskiy
#include "charts/navigation_queries.hpp"
#include "routing/raster.hpp"

#include <ogr_geometry.h>

#include <algorithm>
#include <cmath>
#include <iostream>
#include <numbers>
#include <random>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
void require(bool condition, const std::string &reason) {
    if (!condition)
        throw std::runtime_error(reason);
}

using Points = std::vector<OGRRawPoint>;

// A shape with bays around a centre. It never crosses itself.
Points star(std::mt19937 &random, double x, double y, double radius, int count) {
    std::uniform_real_distribution<double> share(.35, 1);
    Points result;
    for (int i = 0; i < count; ++i) {
        const double angle = 2 * std::numbers::pi * i / count, r = radius * share(random);
        result.push_back({x + r * std::cos(angle), y + r * std::sin(angle)});
    }
    return result;
}

// Extra vertices on the straight edges do not change the shape.
Points divided(const Points &points, int parts) {
    Points result;
    for (size_t i = 0; i < points.size(); ++i) {
        const auto &a = points[i], &b = points[(i + 1) % points.size()];
        for (int k = 0; k < parts; ++k)
            result.push_back({std::lerp(a.x, b.x, double(k) / parts), std::lerp(a.y, b.y, double(k) / parts)});
    }
    return result;
}

void add(OGRPolygon &polygon, const Points &points) {
    OGRLinearRing ring;
    for (const auto &p : points)
        ring.addPoint(p.x, p.y);
    ring.closeRings();
    polygon.addRing(&ring);
}

std::vector<std::uint8_t> encoded(const OGRGeometry &geometry) {
    std::vector<std::uint8_t> wkb(geometry.WkbSize());
    require(geometry.exportToWkb(wkbNDR, wkb.data(), wkbVariantIso) == OGRERR_NONE, "Cannot encode a test shape");
    return wkb;
}

// Windows see all, a part or none of a shape. The runs of an outline have to
// fill the same cells as its geometry.
void testFill() {
    using namespace chart_api::chart::routing;
    std::mt19937 random(11);
    std::uniform_real_distribution<double> place(-60, 60);
    size_t filled = 0, checked = 0;
    for (int n = 0; n < 60; ++n) {
        OGRPolygon shape;
        add(shape, divided(star(random, place(random), place(random), 50, 24), 9));
        const Outline whole(shape);
        for (int k = 0; k < 4; ++k) {
            const Raster grid{place(random) - 20, place(random) - 20, 1.25, .75, 32, 48};
            std::vector<int> direct(grid.count()), cells(grid.count()), rows(grid.count()), edge(grid.count()),
                touched(grid.count());
            grid.fill(static_cast<const OGRGeometry &>(shape), [&](size_t i) { ++direct[i]; });
            grid.fill(whole, [&](size_t i) { ++cells[i]; });
            grid.fill(whole, [&](size_t first, size_t last) {
                for (size_t i = first; i < last; ++i)
                    ++rows[i];
            });
            grid.trace(static_cast<const OGRGeometry &>(shape), [&](size_t i) { edge[i] = 1; });
            grid.trace(whole, [&](size_t i) { touched[i] = 1; });
            require(direct == cells && cells == rows, "The runs of an outline fill other cells");
            require(edge == touched, "The runs of an outline touch other cells");
            for (size_t i = 0; i < grid.count(); i += 37) {
                const OGRPoint centre(grid.west + (i % 32 + .5) * grid.dx, grid.south + (i / 32 + .5) * grid.dy);
                require(cells[i] == (shape.Contains(&centre) ? 1 : 0), "A cell is on the wrong side of a boundary");
                filled += cells[i], ++checked;
            }
        }
    }
    require(filled > checked / 20 && filled < checked, "The windows show only one side of the shapes");
}

// Most sections of a corridor lie well inside or outside a large area. Compare
// every way to find out with plane geometry, except within the tolerance of it.
void testSections() {
    constexpr double latitude = 41, longitude = -70, degree = 111'320, radius = 60, tolerance = 40;
    const double east = degree * std::cos(latitude * std::numbers::pi / 180), north = 111'050;
    const auto metric = [&](const OGRGeometry &shape) {
        std::unique_ptr<OGRGeometry> copy(shape.clone());
        const auto map = [&](OGRSimpleCurve &line) {
            for (int i = 0; i < line.getNumPoints(); ++i)
                line.setPoint(i, (line.getX(i) - longitude) * east, (line.getY(i) - latitude) * north);
        };
        if (wkbFlatten(copy->getGeometryType()) == wkbLineString)
            map(*copy->toLineString());
        else
            for (auto *ring : *copy->toPolygon())
                map(*ring);
        return copy;
    };
    std::mt19937 random(23);
    std::uniform_real_distribution<double> place(-.12, .12), size(.004, .16);
    int hits = 0, misses = 0;
    for (int route = 0; route < 6; ++route) {
        chart::NavigationQuery query;
        query.kind = chart::NavigationQueryKind::corridor;
        query.radiusMetres = radius;
        for (int i = 0; i < 6; ++i)
            query.points.push_back({longitude + place(random), latitude + place(random)});
        const chart::CorridorSections sections(query);
        for (int n = 0; n < 40; ++n) {
            const auto outside = star(random, longitude + place(random), latitude + place(random), size(random), 30);
            OGRPolygon plain, detailed;
            add(plain, outside);
            add(detailed, divided(outside, 12));
            const auto legs = sections.legs(encoded(detailed));
            require(legs == sections.legs(encoded(detailed)), "The second look at a shape differs");
            const auto simple = sections.legs(encoded(plain));
            const auto flat = metric(plain);
            for (size_t leg = 0; leg + 1 < query.points.size(); ++leg) {
                OGRLineString line;
                line.addPoint(query.points[leg].longitude, query.points[leg].latitude);
                line.addPoint(query.points[leg + 1].longitude, query.points[leg + 1].latitude);
                const double metres = metric(line)->Distance(flat.get());
                if (std::abs(metres - radius) < tolerance)
                    continue;
                const bool expected = metres < radius;
                (expected ? hits : misses) += 1;
                require((std::ranges::find(legs, leg) != legs.end()) == expected, "Wrong legs of a detailed area");
                require((std::ranges::find(simple, leg) != simple.end()) == expected, "Wrong legs of a simple area");
            }
        }
    }
    require(hits > 200 && misses > 200, "The areas do not test both sides");
}

// Water between two areas counts, also where one alone covers most sections.
void testCoverage() {
    chart::NavigationQuery query;
    query.kind = chart::NavigationQueryKind::corridor;
    query.radiusMetres = 50;
    query.points = {{-70.1, 41}, {-69.9, 41.02}, {-69.8, 41}};
    const auto area = [](double west, double from) {
        OGRPolygon polygon;
        add(polygon, divided({{west, 40.9}, {west, 41.1}, {from, 41.1}, {from, 40.9}}, 40));
        return encoded(polygon);
    };
    const auto left = area(-70.2, -69.95), right = area(-69.95, -69.7), apart = area(-69.94, -69.7);
    const auto covered = [&](const std::vector<std::uint8_t> &a, const std::vector<std::uint8_t> &b,
                             std::vector<chart::GeoPoint> *gaps) {
        std::vector<chart::CorridorEvidence> cells(2);
        cells[0].coverage = cells[0].depths = {a};
        cells[1].coverage = cells[1].depths = {b};
        const chart::CorridorSections sections(query);
        require(sections.covers(cells, false) == sections.covers(cells, true), "Coverage differs from its depths");
        return sections.covers(cells, true, gaps);
    };
    std::vector<chart::GeoPoint> gaps;
    require(covered(left, right, &gaps) && gaps.empty(), "Two adjoining areas leave a gap");
    require(!covered(left, apart, &gaps) && gaps.size() == 1 && gaps[0].longitude > -69.951 && gaps[0].longitude < -69.939,
            "Missed the gap between two areas");
}
} // namespace

int main() try {
    testFill();
    testSections();
    testCoverage();
    return 0;
} catch (const std::exception &error) {
    std::cerr << error.what() << '\n';
    return 1;
}
