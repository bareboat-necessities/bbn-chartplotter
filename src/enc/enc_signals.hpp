/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "enc/feature_model.hpp"

#include <span>
#include <string>

class OGRFeature;

namespace chart {

struct EncPoint;

// Chart labels for S-57 LIGHTS and FOGSIG objects. Empty means there are
// no usable signal attributes; neither function infers an unencoded rhythm.
[[nodiscard]] std::string encLightCode(const OGRFeature& feature);
// The same for the normalized attributes of a light.
[[nodiscard]] std::string encLightCode(std::span<const FeatureAttribute> attributes);
// The normalized attributes of a light with the group of an S-57 chart, which
// the crosswalk leaves in the source attributes.
void restoreLightGroup(ChartFeature& light);
[[nodiscard]] std::string encFogSignalCode(const OGRFeature& feature);
[[nodiscard]] std::string encFogSignalCode(const EncPoint& point);

} // namespace chart
