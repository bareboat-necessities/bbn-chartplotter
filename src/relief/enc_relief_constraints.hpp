/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "core/chart.hpp"

#include <cstddef>
#include <functional>
#include <stop_token>

class OGRGeometry;

namespace chart {

// Sample the interior of each edge of a contour already cut at metadata
// boundaries. The open-edge policy avoids creating two numeric observations
// at a cut where neither source establishes a single boundary value. Even an
// edge much shorter than the requested spacing contributes an interior point.
std::size_t visitSegmentedContour(const OGRGeometry& geographic, double referenceLongitude,
                                  double groundSpacing, std::size_t maxSamples,
                                  const std::function<void(Point)>& visitor, std::stop_token stop = {});

} // namespace chart
