/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "charts/spatial_partition.hpp"
#include "core/coordinates.hpp"
#include "relief/enc_relief_constraints.hpp"
#include "relief/terrain_constraints.hpp"

#include <ogr_geometry.h>

#include <cmath>
#include <iostream>
#include <set>
#include <stdexcept>

namespace {

using namespace chart;

void expect(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

void sampleNarrowDatumWithoutDuplicateEndpoints() {
    SpatialPartition partition(0.0);
    OGRLinearRing ring;
    ring.addPoint(0.000011, -0.001);
    ring.addPoint(0.000011, 0.001);
    ring.addPoint(0.000012, 0.001);
    ring.addPoint(0.000012, -0.001);
    ring.closeRings();
    OGRPolygon area;
    area.addRing(&ring);
    partition.add(area, 1);

    OGRLineString contour;
    contour.addPoint(0.0, 0.0);
    contour.addPoint(0.00005, 0.0);
    std::vector<ReliefControl> samples;
    constexpr float elevation = -4.25F;
    partition.visit(contour, [&](const OGRGeometry& piece, std::span<const std::size_t> region) {
        const std::uint16_t datum = region.empty() ? 0 : 1;
        visitSegmentedContour(piece, 0.0, 8.0, 16, [&](Point point) {
            samples.push_back({point, elevation, ReliefControlKind::depth, datum});
        });
    });
    expect(samples.size() == 3, "Sub-interval datum produced no segment sample");
    std::set<double> positions;
    int inherited = 0;
    for (const auto& sample : samples) {
        expect(positions.insert(sample.position.x).second, "Duplicate sample at a cut point");
        expect(sample.elevation == elevation, "Contour depth normalization changed the encoded observation");
        const bool isInside = sample.position.x > toProjected({0.000011, 0}).x &&
                              sample.position.x < toProjected({0.000012, 0}).x;
        expect((sample.datum == 1) == isInside, "Sample received a datum from across the boundary");
        inherited += isInside;
    }
    expect(inherited == 1, "Narrow area did not contribute exactly one sample");
}

void antimeridianSampleAndBudget() {
    OGRLineString contour;
    contour.addPoint(179.99996, 0);
    contour.addPoint(-179.99996, 0);
    std::vector<ReliefControl> samples;
    const auto emit = [&](Point point) { samples.push_back({point, 0.5F, ReliefControlKind::depth, 2}); };
    const auto limit = visitSegmentedContour(contour, 180, 0.1, 2, emit);
    expect(limit == 2 && samples.size() == 2, "Contour sampling exceeded its remaining allocation");
    const double center = toProjected({180, 0}).x;
    expect(samples[0].position.x < center && samples[0].position.x > center - 10 &&
           samples[1].position.x > center && samples[1].position.x < center + 10,
           "Contour travelled the long way around the antimeridian");
    expect(samples[0].elevation == 0.5F && samples[1].datum == 2,
           "Drying elevation sign or datum was changed");
    std::stop_source stop;
    stop.request_stop();
    expect(visitSegmentedContour(contour, 180, 0.1, 2, emit, stop.get_token()) == 0,
           "Cancelled contour emitted samples");
}

} // namespace

int main() {
    try {
        sampleNarrowDatumWithoutDuplicateEndpoints();
        antimeridianSampleAndBudget();
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
