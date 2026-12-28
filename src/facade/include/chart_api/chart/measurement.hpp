#pragma once
#include "common.hpp"
#include <span>
#include <vector>

namespace chart_api::chart {
struct Leg {
    double distanceMetres;
    double initialBearingDegrees;
    double finalBearingDegrees;
    double constantHeadingMetres;
};
struct Measurement {
    std::vector<Leg> legs;
    double totalMetres{};
};
// WGS84 ellipsoid, with bearings clockwise from true north.
Result<Leg> measureLeg(GeoPosition from, GeoPosition to);
Result<Measurement> measure(std::span<const GeoPosition>);
Result<GeoPosition> destination(GeoPosition, double bearingDegrees, double distanceMetres);
} // namespace chart_api::chart
