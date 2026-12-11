/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "enc/feature_model.hpp"

class OGRGeometry;

namespace chart {

// The complete FOSSGIS marine surface supports a land complement within
// an exact Geofabrik extract footprint. Local sidecars can have partial coverage.
void decodeOpenSeaMapMarineSurface(const std::filesystem::path& ocean, OGRGeometry& footprint,
                                  std::string_view cell, const std::filesystem::path& workspace,
                                  std::size_t workingBytes, std::uintmax_t temporaryDiskBytes,
                                  std::stop_token stop, const ChartRecordConsumer& consume);

} // namespace chart
