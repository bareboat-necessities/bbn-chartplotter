/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include <memory>
#include <stop_token>

class OGRGeometry;
class OGRMultiPolygon;

namespace chart {

class ResourceManager;

// Attempts a faster union for large edge-matched coverages. An empty pointer
// leaves general polygon overlay to the caller.
std::unique_ptr<OGRGeometry> tryUnionEncReliefCoverage(const OGRMultiPolygon& polygons, std::stop_token stop,
                                                      const ResourceManager* resources);

} // namespace chart
