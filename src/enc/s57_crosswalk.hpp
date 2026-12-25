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

// The class name (CLSNAM) of a NEWOBJ record that only places CM93 text on a chart.
// The text itself is in OBJNAM. Mostly it names a place.
inline constexpr std::string_view chartTextClass = "Chart text";

const char* s57FeatureType(const EncPoint& feature, int primitive);
const Attribute* s57Attribute(std::string_view source);
const Attribute* s101Attribute(std::string_view target);
std::string_view s101FeatureAcronym(std::string_view type);
int s101VerticalTechnique(int s57_value);

} // namespace chart
