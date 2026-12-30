// Copyright (c) 2026 Mikhail Grushinskiy
#include "charts/navigation_queries.hpp"
#include "routing/raster.hpp"

#include <ogr_geometry.h>

#include <algorithm>
#include <cmath>
#include <iostream>
#include <limits>
#include <numbers>
#include <random>
#include <stdexcept>
#include <string>
#include <tuple>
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

// Windows see all, a part or none of a shape with a hole. Compare the cells with
// plane geometry.
void testFill() {
    using namespace chart_api::chart::routing;
    std::mt19937 random(11);
    std::uniform_real_distribution<double> place(-60, 60);
    size_t filled = 0, checked = 0;
    for (int n = 0; n < 60; ++n) {
        const double x = place(random), y = place(random);
        OGRPolygon shape;
        add(shape, divided(star(random, x, y, 50, 24), 9));
        add(shape, divided(star(random, x, y, 14, 12), 7));
        const Outline whole(shape);
        for (int k = 0; k < 4; ++k) {
            const Raster grid{place(random) - 20, place(random) - 20, 1.25, .75, 32, 48};
            std::vector<int> cells(grid.count()), rows(grid.count()), edge(grid.count());
            grid.fill(whole, [&](size_t i) { ++cells[i]; });
            grid.fill(whole, [&](size_t first, size_t last) {
                for (size_t i = first; i < last; ++i)
                    ++rows[i];
            });
            grid.trace(whole, [&](size_t i) { edge[i] = 1; });
            require(cells == rows, "Whole rows fill other cells");
            const std::unique_ptr<OGRGeometry> boundary(shape.Boundary());
            for (size_t i = 0; i < grid.count(); i += 37) {
                const double west = grid.west + double(i % 32) * grid.dx, south = grid.south + double(i / 32) * grid.dy;
                const OGRPoint centre(west + .5 * grid.dx, south + .5 * grid.dy);
                require(cells[i] == (shape.Contains(&centre) ? 1 : 0), "A cell is on the wrong side of a boundary");
                OGREnvelope cell;
                cell.Merge(west, south);
                cell.Merge(west + grid.dx, south + grid.dy);
                const auto square = rectangle(cell);
                require(edge[i] == (boundary->Intersects(&square) ? 1 : 0),
                        "A boundary touches another cell");
                filled += cells[i], ++checked;
            }
        }
    }
    require(filled > checked / 20 && filled < checked, "The windows show only one side of the shapes");
}

// The same island in charts that do and do not split longitudes at 180 degrees.
void testDateLine() {
    using chart_api::chart::routing::Outline;
    OGRPolygon wrapped, whole;
    add(wrapped, {{179.5, 1}, {-179.5, 1}, {-179.5, 2}, {179.5, 2}});
    add(wrapped, {{-179.9, 1.4}, {179.9, 1.4}, {179.9, 1.6}, {-179.9, 1.6}});
    const Outline island(wrapped);
    require(island.box.MinX == 179.5 && island.box.MaxX == 180.5, "An island on the date line became as wide as the world");
    add(whole, {{-180, -80}, {180, -80}, {180, 80}, {-180, 80}});
    const Outline world(whole);
    require(world.box.MinX == -180 && world.box.MaxX == 180, "An area around the world lost its width");
    // Two holes on the date line, whichever comes first.
    const Points holes[]{{{-179.75, 1.1}, {-179.6, 1.1}, {-179.6, 1.3}, {-179.75, 1.3}},
                         {{-179.9, 1.6}, {-179.8, 1.6}, {-179.8, 1.8}, {-179.9, 1.8}}};
    for (const bool first : {true, false}) {
        OGRPolygon shore;
        add(shore, {{179.5, 1}, {-179.5, 1}, {-179.5, 2}, {179.5, 2}});
        add(shore, holes[first ? 0 : 1]);
        add(shore, holes[first ? 1 : 0]);
        const Outline land(shore);
        for (const auto &[x, y, expected] : {std::tuple{180.15, 1.7, 0}, {180.3, 1.2, 0}, {180.15, 1.2, 1}, {179.6, 1.5, 1}}) {
            int filled = 0;
            chart_api::chart::routing::Raster{x - .01, y - .01, .02, .02, 1, 1}.fill(land, [&](size_t) { filled = 1; });
            require(filled == expected, "A hole of an island lies on the wrong side of the date line");
        }
    }
}

// Areas that overlap, and a line among them.
void testParts() {
    using namespace chart_api::chart::routing;
    OGRGeometryCollection parts;
    for (const auto &[west, east] : {std::pair{0., 4.}, {2., 6.}}) {
        OGRPolygon area;
        add(area, {{west, 0}, {east, 0}, {east, 1}, {west, 1}});
        parts.addGeometry(&area);
    }
    OGRLineString line;
    line.addPoint(3.2, -1);
    line.addPoint(3.2, 2);
    parts.addGeometry(&line);
    std::string cells(8, '0');
    Raster{0, 0, 1, 1, 8, 1}.fill(Outline(parts), [&](size_t i) { cells[i] = '1'; });
    require(cells == "11111100", "Parts of a shape cancel each other: " + cells);
}

// A damaged vertex has no place on a map.
void testDamagedVertices() {
    using namespace chart_api::chart::routing;
    const Raster grid{-4, -4, .25, .25, 32, 32};
    for (const double bad : {std::numeric_limits<double>::quiet_NaN(), std::numeric_limits<double>::infinity()})
        for (int damaged = 0; damaged < 4; ++damaged)
            for (const bool east : {false, true}) {
                Points corners{{-2, -2}, {2, -2}, {2, 2}, {-2, 2}};
                (east ? corners[size_t(damaged)].x : corners[size_t(damaged)].y) = bad;
                OGRPolygon area;
                add(area, corners);
                size_t cells = 0;
                const Outline outline(area);
                grid.fill(outline, [&](size_t i) { cells += i < grid.count(); });
                grid.trace(outline, [&](size_t i) { cells += i < grid.count(); });
                require(cells > 100 && cells < 300, "A damaged vertex spreads over the map");
            }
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
    testDateLine();
    testParts();
    testDamagedVertices();
    testSections();
    testCoverage();
    return 0;
} catch (const std::exception &error) {
    std::cerr << error.what() << '\n';
    return 1;
}
