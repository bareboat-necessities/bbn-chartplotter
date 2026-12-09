/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "terrain/mesh.hpp"

#include <stop_token>

class GDALDataset;
class OGRCoordinateTransformation;

namespace harbor {

// Places symbols at the encoded feature heights and depths. For an area or a
// line, the position identifies its footprint, rather than a measured extremum.
void appendChartFeatures(GDALDataset& dataset, OGRCoordinateTransformation& projection,
                         Mesh& mesh, double gridMeters, double elevationOffsetMeters = 0.0,
                         std::stop_token stop = {});

} // namespace harbor
