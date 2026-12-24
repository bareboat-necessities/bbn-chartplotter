/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "enc/s57_vocabulary.hpp"
#include "portrayal/scene.hpp"

#include <algorithm>
#include <string>
#include <string_view>
#include <utility>

namespace chart {

// Attributes of a mark, under the names of the standard that supplied it.
inline auto find(const EncPoint& point, Field name) {
    return std::ranges::find(point.attributes, name.in(point.native_s101), &std::pair<std::string, std::string>::first);
}

inline bool has(const EncPoint& point, Field name) { return find(point, name) != point.attributes.end(); }

inline std::string_view get(const EncPoint& point, Field name) {
    const auto field = find(point, name);
    return field == point.attributes.end() ? std::string_view{} : std::string_view(field->second);
}

inline void add(EncPoint& point, Field name, std::string value) {
    point.attributes.emplace_back(name.in(point.native_s101), std::move(value));
}

// CATMOR, which S-101 replaces with a feature type for each kind of mooring.
inline std::string_view mooringCategory(const EncPoint& point) {
    if (!point.native_s101) return get(point, "CATMOR");
    return point.s101_type == "Dolphin" ? "1" : point.s101_type == "Bollard" ? "3" :
           point.s101_type == "MooringBuoy" ? "7" : "";
}

inline bool mooringBuoy(const EncPoint& point) { return point.acronym == "MORFAC" && mooringCategory(point) == "7"; }

// The signal groups of a light, fog signal or racon as S-57 joins them. S-101 repeats the attribute instead.
std::string signalGroups(const EncPoint& point);

} // namespace chart
