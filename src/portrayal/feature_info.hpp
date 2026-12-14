/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "portrayal/scene.hpp"

#include <iosfwd>
#include <span>
#include <string_view>

namespace chart {

std::string feature_attribute(std::string_view code, std::string_view value);
std::string feature_title(const FeatureInfo& feature);
void write_feature_info(std::ostream& out, std::span<const FeatureInfo> features, std::string_view acronym);

} // namespace chart
