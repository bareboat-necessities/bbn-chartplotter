/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include <functional>

class GDALDataset;
class OGRLineString;

namespace chart {

// Apply the shared-edge selection from S-101 DEPARE03 to an S-57 cell.
// Open the dataset with RETURN_LINKAGES and RETURN_PRIMITIVES enabled.
// Selected explicit depth contours are handled by the ordinary curve pass.
void for_each_safety_boundary(GDALDataset& dataset, double safety_contour,
                              const std::function<void(const OGRLineString&, bool dashed)>& emit);

// Visit the complete lines of S-57 edges with low positional accuracy.
void for_each_approximate_edge(GDALDataset& dataset,
                               const std::function<void(int, const OGRLineString&)>& emit);

} // namespace chart
