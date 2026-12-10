/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "relief/enc_relief_constraints.hpp"

#include "core/coordinates.hpp"

#include <ogr_geometry.h>

#include <algorithm>
#include <cmath>
#include <numbers>

namespace chart {

std::size_t visitSegmentedContour(const OGRGeometry& geographic, double referenceLongitude,
                                  double groundSpacing, std::size_t maxSamples,
                                  const std::function<void(Point)>& visitor, std::stop_token stop) {
    if (wkbFlatten(geographic.getGeometryType()) != wkbLineString || !(groundSpacing > 0) ||
        !std::isfinite(groundSpacing) || !std::isfinite(referenceLongitude) ||
        maxSamples == 0 || stop.stop_requested()) return 0;
    const auto& line = *geographic.toLineString();
    if (line.getNumPoints() < 2) return 0;
    const auto aligned = [&](int index, double reference) {
        return GeoPoint{reference + std::remainder(line.getX(index) - reference, 360.0), line.getY(index)};
    };
    std::size_t added = 0;
    auto start = aligned(0, referenceLongitude);
    auto projectedStart = toProjected(start);
    for (int i = 1; i < line.getNumPoints() && added < maxSamples && !stop.stop_requested(); ++i) {
        const auto end = aligned(i, start.longitude);
        const auto projectedEnd = toProjected(end);
        const auto latitude = std::clamp(std::lerp(line.getY(i - 1), line.getY(i), 0.5),
                                         -maximumLatitude, maximumLatitude);
        const auto groundLength = std::hypot(projectedEnd.x - projectedStart.x, projectedEnd.y - projectedStart.y) *
                                  std::cos(latitude * (std::numbers::pi / 180.0));
        if (std::isfinite(groundLength) && groundLength > 0) {
            const auto samples = std::ceil(groundLength / groundSpacing);
            const auto remaining = maxSamples - added;
            const auto count = samples < static_cast<double>(remaining) ? static_cast<std::size_t>(samples)
                                                                        : remaining;
            for (std::size_t sample = 0; sample < count && !stop.stop_requested(); ++sample) {
                const auto fraction = (static_cast<double>(sample) + 0.5) / static_cast<double>(count);
                // Interpolate in the coordinate system that defined the
                // boundary. A projected chord may leave a thin datum region.
                visitor(toProjected({std::lerp(start.longitude, end.longitude, fraction),
                                     std::lerp(start.latitude, end.latitude, fraction)}));
                ++added;
            }
        }
        start = end;
        projectedStart = projectedEnd;
    }
    return added;
}

} // namespace chart
