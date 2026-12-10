/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "charts/spatial_partition.hpp"
#include "scheduler/resource_manager.hpp"

#include <ogr_geometry.h>

#include <algorithm>
#include <cmath>
#include <iostream>
#include <map>
#include <stdexcept>
#include <vector>

namespace {

using namespace chart;

void expect(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

std::unique_ptr<OGRGeometry> geometry(const char* wkt) {
    OGRGeometry* shape{};
    expect(OGRGeometryFactory::createFromWkt(&wkt, nullptr, &shape) == OGRERR_NONE, "Could not read test geometry");
    return std::unique_ptr<OGRGeometry>(shape);
}

using Ids = std::vector<std::size_t>;
using Totals = std::map<Ids, double>;

Totals measure(const SpatialPartition& partition, const OGRGeometry& query) {
    Totals totals;
    partition.visit(query, [&](const OGRGeometry& piece, std::span<const std::size_t> ids) {
        const auto type = wkbFlatten(piece.getGeometryType());
        expect(type == wkbLineString || type == wkbPolygon, "Clipped piece changed dimension");
        const auto amount = type == wkbLineString ? piece.toLineString()->get_Length() : piece.toPolygon()->get_Area();
        totals[{ids.begin(), ids.end()}] += amount;
    });
    return totals;
}

void near(double actual, double expected, const char* message) {
    expect(std::abs(actual - expected) < 1e-8, message);
}

void contourCrossesNarrowAndConflictingAreas() {
    SpatialPartition partition(0);
    partition.add(*geometry("POLYGON ((1 -1, 1 1, 1.00001 1, 1.00001 -1, 1 -1))"), 8);
    partition.add(*geometry("POLYGON ((2 -1, 2 1, 6 1, 6 -1, 2 -1))"), 3);
    partition.add(*geometry("POLYGON ((4 -1, 4 1, 8 1, 8 -1, 4 -1))"), 1);
    const auto totals = measure(partition, *geometry("LINESTRING (0 0, 9 0)"));
    expect(totals.size() == 5, "Expected uncovered, two exclusive, narrow and conflicting contour pieces");
    near(totals.at({8}), 0.00001, "Sub-metre datum area was lost");
    near(totals.at({1, 3}), 2, "Overlapping datum region was not isolated");
    near(totals.at({1}), 2, "Wrong east-only contour length");
    near(totals.at({3}), 2, "Wrong west-only contour length");
    near(totals.at({}), 2.99999, "Uncovered contour length was changed");
}

void depthAreasAndHoles() {
    SpatialPartition partition(0);
    partition.add(*geometry("MULTIPOLYGON (((1 1, 1 5, 5 5, 5 1, 1 1), (2 2, 3 2, 3 3, 2 3, 2 2)),"
                            "((6 1, 6 2, 7 2, 7 1, 6 1)))"), 2);
    const auto totals = measure(partition,
        *geometry("MULTIPOLYGON (((0 0, 0 4, 4 4, 4 0, 0 0)), ((5 0, 5 5, 8 5, 8 0, 5 0)))"));
    near(totals.at({2}), 9, "Datum and subject polygon holes/multipart had incorrect covered area");
    near(totals.at({}), 22, "Depth area partition did not preserve its area");
}

void sharedBoundaryAndSoundingZ() {
    SpatialPartition partition(0);
    partition.add(*geometry("POLYGON ((0 0, 0 2, 1 2, 1 0, 0 0))"), 1);
    partition.add(*geometry("POLYGON ((1 0, 1 2, 2 2, 2 0, 1 0))"), 2);
    expect(partition.covering(1, 1) == Ids{1, 2}, "Prepared point index ignored a boundary claim");
    expect(partition.covering(1.5, 1) == Ids{2}, "Prepared point index reused a stale candidate");
    const auto shared = measure(partition, *geometry("LINESTRING (1 -1, 1 3)"));
    near(shared.at({1, 2}), 2, "Same-dimensional shared boundary did not receive both datum claims");
    near(shared.at({}), 2, "Shared boundary was included twice");
    const auto touch = measure(partition, *geometry("LINESTRING (-1 -1, 0 0, -1 1)"));
    expect(touch.size() == 1 && touch.contains({}), "Vertex-only touch produced a contour piece");

    const std::vector<Ids> expected{{1}, {1, 2}, {2}, {}};
    const std::vector<double> depths{-1.23, 2, 3, 4};
    std::size_t count{};
    partition.visit(*geometry("MULTIPOINT Z ((0.5 1 -1.23), (1 1 2), (1.5 1 3), (3 1 4))"),
        [&](const OGRGeometry& point, std::span<const std::size_t> ids) {
            expect(count < expected.size() && Ids(ids.begin(), ids.end()) == expected[count],
                   "Incorrect individual sounding region membership");
            near(point.toPoint()->getZ(), depths[count++], "Sounding Z changed");
        });
    expect(count == expected.size(), "Not all sounding observations were emitted");
}

void antimeridianAndSliver() {
    // A partition whose reference is far from the source still selects the
    // correct world copy, including an area encoded entirely across the seam.
    SpatialPartition partition(0);
    partition.add(*geometry("POLYGON ((179.6 -1, 179.6 1, -179.6 1, -179.6 -1, 179.6 -1),"
                            "(179.8 -0.5, -179.8 -0.5, -179.8 0.5, 179.8 0.5, 179.8 -0.5))"), 0);
    partition.add(*geometry("POLYGON ((-179.3 -1, -179.3 1, -179.2 1, -179.2 -1, -179.3 -1))"), 1);
    expect(partition.covering(180.15, 0).empty(), "Wrapped point fell inside a datum hole");
    expect(partition.covering(180.75, 0) == Ids{1}, "Wrapped point lost its area candidate");
    const auto wrapped = measure(partition, *geometry("LINESTRING (179 0, -179 0)"));
    near(wrapped.at({0}), 0.4, "Antimeridian hole was filled or geometry wrapped the long way");
    near(wrapped.at({1}), 0.1, "Adjacent world copy was not included");
    near(wrapped.at({}), 1.5, "Antimeridian partition changed the length");
}

void cancellationAndResourcePressure() {
    auto resources = std::make_shared<ResourceManager>();
    {
        SpatialPartition partition(0, resources);
        partition.add(*geometry("POLYGON ((0 0, 0 2, 1 2, 1 0, 0 0))"), 1);
        std::stop_source stop;
        std::size_t count{};
        partition.visit(*geometry("MULTIPOINT ((0 0), (0.5 1))"), [&](const auto&, auto) {
            ++count;
            stop.request_stop();
        }, stop.get_token());
        expect(count == 1, "Topology traversal did not observe cancellation between parts");
        expect(resources->snapshot().temporaryBytes != 0, "Resident topology index was not charged");
    }
    expect(resources->snapshot().temporaryBytes == 0, "Topology leaked its resource reservation");

    ResourceBudgets limits;
    limits.temporaryBytes = 1024;
    SpatialPartition blocked(0, std::make_shared<ResourceManager>(limits));
    bool rejected = false;
    try {
        blocked.add(*geometry("POLYGON ((0 0, 0 2, 1 2, 1 0, 0 0))"), 1);
    } catch (const ResourcePressure&) {
        rejected = true;
    }
    expect(rejected, "Topology index ignored its reservation budget");
    expect(measure(SpatialPartition(0), *geometry("LINESTRING (0 0, 0 0)")).empty(),
           "Degenerate contour produced a depth segment");
}

void decimalEdgesStayClosedAndCoincident() {
    SpatialPartition partition(1);
    constexpr int side = 20;
    for (int y = 0; y < side; ++y) {
        for (int x = 0; x < side; ++x) {
            OGRLinearRing ring;
            ring.addPoint(x * 0.1, y * 0.1);
            ring.addPoint(x * 0.1, (y + 1) * 0.1);
            ring.addPoint((x + 1) * 0.1, (y + 1) * 0.1);
            ring.addPoint((x + 1) * 0.1, y * 0.1);
            ring.closeRings();
            OGRPolygon area;
            area.addRing(&ring);
            partition.add(area, y * side + x);
        }
    }
    for (int y = 0; y < side; ++y) {
        for (int x = 0; x < side; ++x) {
            expect(partition.covering((x + 0.5) * 0.1, (y + 0.5) * 0.1) ==
                       Ids{static_cast<std::size_t>(y * side + x)},
                   "Decimal ring failed to cover its interior");
        }
    }
    expect(partition.covering(0.1, 0.1) == Ids{0, 1, 20, 21}, "Coincident decimal boundaries did not partition exactly");
}

} // namespace

int main() {
    try {
        contourCrossesNarrowAndConflictingAreas();
        depthAreasAndHoles();
        sharedBoundaryAndSoundingZ();
        antimeridianAndSliver();
        cancellationAndResourcePressure();
        decimalEdgesStayClosedAndCoincident();
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
