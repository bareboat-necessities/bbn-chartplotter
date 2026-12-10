/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include <string_view>

namespace chart {

struct EncPoint;

enum class ValueKind { integer, list, scaled, text_list, radar_conspicuous };

struct Attribute {
    std::string_view source;
    const char* target;
    ValueKind kind;
};

const char* s57FeatureType(const EncPoint& feature, int primitive);
const Attribute* s57Attribute(std::string_view source);
const Attribute* s101Attribute(std::string_view target);
std::string_view s101FeatureAcronym(std::string_view type);
int s101VerticalTechnique(int s57_value);

} // namespace chart
