/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

class OGRFeature;

namespace chart {

enum class EncLabelKind { feature, light, fogSignal };

struct EncLabel {
    std::string text;
    int priority{};
    double scaleFactor{};
    bool besideMark{};
    EncLabelKind kind{EncLabelKind::feature};
};

std::optional<EncLabel> encLabel(std::string_view layer, const OGRFeature& feature);
bool reliefGeographicClass(std::string_view layer);

} // namespace chart
