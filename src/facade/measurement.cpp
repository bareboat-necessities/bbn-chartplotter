#include "core/coordinates.hpp"
#include <chart_api/chart/measurement.hpp>
#include <stdexcept>

namespace chart_api::chart {
Result<Leg> measureLeg(GeoPosition from, GeoPosition to) {
    try {
        ::chart::GeoPoint a{from.longitude, from.latitude}, b{to.longitude, to.latitude};
        const auto leg = ::chart::geodesicInverse(a, b);
        return Leg{leg.distanceMetres, leg.initialBearingDegrees, leg.finalBearingDegrees,
                   ::chart::rhumbDistance(a, b)};
    } catch (const std::invalid_argument& error) {
        return Error{ErrorCode::invalidArgument, error.what()};
    }
}
Result<Measurement> measure(std::span<const GeoPosition> path) {
    if (path.size() < 2)
        return Error{ErrorCode::invalidArgument, "A path needs at least two points"};
    Measurement result;
    result.legs.reserve(path.size() - 1);
    for (size_t i = 1; i < path.size(); i++) {
        auto leg = measureLeg(path[i - 1], path[i]);
        if (!leg)
            return leg.error();
        result.legs.push_back(leg.value());
        result.totalMetres += leg.value().distanceMetres;
    }
    return result;
}
Result<GeoPosition> destination(GeoPosition p, double bearing, double distance) {
    try {
        auto b = ::chart::geodesicDirect({p.longitude, p.latitude}, bearing, distance);
        return GeoPosition{b.latitude, b.longitude};
    } catch (const std::invalid_argument& error) {
        return Error{ErrorCode::invalidArgument, error.what()};
    }
}
} // namespace chart_api::chart
