#pragma once

#include "enc/feature_model.hpp"
#include "portrayal/chart1_patterns.hpp"
#include "portrayal/enc.hpp"
#include <optional>
#include <string_view>
#include <utility>
#include <vector>

namespace chart::native_enc_detail {
// The stroke of a maritime limit in community data, if the class is one.
std::optional<Chart1Stroke> osea_limit_stroke(std::string_view acronym, const std::vector<FeatureAttribute>& source);
// Whether a list of land region categories names a cave, and its chart caption.
bool osea_cave(std::string_view categories);
std::string osea_cave_label(std::string_view name);
std::pair<EncOrigin, std::optional<double>> scanEncRecords(const ChartRecordSource& source,
                                                          std::optional<EncOrigin> origin,
                                                          const PortrayalSettings& settings, std::stop_token stop);
}
