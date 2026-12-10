/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "enc/feature_model.hpp"

#include <algorithm>
#include <charconv>

namespace chart {

// GDAL exposes enumerated attributes as native lists, single codes, or text.
template <class Predicate>
bool encodedObservationCode(const AttributeValue* attribute, const Predicate& matches) {
    if (!attribute) return false;
    if (const auto* codes = std::get_if<std::vector<std::int64_t>>(attribute)) {
        return std::ranges::any_of(*codes, matches);
    }
    if (const auto* code = std::get_if<std::int64_t>(attribute)) return matches(*code);
    const auto parse = [&](std::string_view text) {
        while (text.starts_with(' ')) text.remove_prefix(1);
        while (text.ends_with(' ')) text.remove_suffix(1);
        std::int64_t code{};
        const auto result = std::from_chars(text.data(), text.data() + text.size(), code);
        return result.ec == std::errc{} && result.ptr == text.data() + text.size() && matches(code);
    };
    if (const auto* codes = std::get_if<std::vector<std::string>>(attribute)) {
        return std::ranges::any_of(*codes, parse);
    }
    if (const auto* raw = std::get_if<std::string>(attribute)) {
        for (std::string_view remaining = *raw; !remaining.empty();) {
            const auto comma = remaining.find(',');
            if (parse(remaining.substr(0, comma))) return true;
            if (comma == remaining.npos) break;
            remaining.remove_prefix(comma + 1);
        }
    }
    return false;
}

enum class ChartedHazardDepth { unknown, reported, leastDepth, clearance };

// IHO S-57 UOC §§6.2, 6.5–6.6 and S-101 DCEG qualityOfVerticalMeasurement.
// A safe clearance above an object can be encoded in VALSOU/valueOfSounding
// even when the least depth is unknown. It is never an observed bottom height.
inline ChartedHazardDepth chartedHazardDepthKind(std::optional<double> depth, const AttributeValue* quality) {
    if (!depth || encodedObservationCode(quality, [](auto code) { return code == 2 || code == 5; })) {
        return ChartedHazardDepth::unknown;
    }
    if (encodedObservationCode(quality, [](auto code) { return code == 7; })) return ChartedHazardDepth::clearance;
    if (encodedObservationCode(quality, [](auto code) { return code == 3 || code == 4 || code >= 8; })) {
        return ChartedHazardDepth::reported;
    }
    if (encodedObservationCode(quality, [](auto code) { return code == 1 || code == 6; })) {
        return ChartedHazardDepth::leastDepth;
    }
    return ChartedHazardDepth::reported;
}

} // namespace chart
