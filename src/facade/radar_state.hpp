#pragma once
#include "include/chart_api/chart/radar.hpp"

namespace chart_api::chart::detail {
struct RadarImage {
    RadarSource source;
    RadarStyle style;
    std::vector<std::shared_ptr<const RadarSpoke>> rows;
    std::uint64_t bytes{}, uploads{};
    std::optional<bool> limited; // No report if drawing stopped before GPU preparation.
};
struct RadarAccess {
    static std::vector<RadarImage> take(Radar &, RadarTime);
    static void report(Radar &, const std::vector<RadarImage> &);
};
} // namespace chart_api::chart::detail
