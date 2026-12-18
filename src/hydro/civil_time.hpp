#pragma once
#include "hydro/hydro.hpp"
#include <format>

namespace chart::hydro {
// Resolve zone data only on the acquisition worker. Unknown zones and
// platforms without an installed timezone database stay in UTC.
inline void prepareCivilTime(Series& series, std::string_view zone) {
    series.offsets.clear();
#if defined(__cpp_lib_chrono) && __cpp_lib_chrono >= 201907L
    if ((series.samples.empty() && series.events.empty()) || zone.empty()) return;
    try {
        auto* tz = std::chrono::locate_zone(zone);
        auto at = series.samples.empty() ? series.events.front().utc : series.samples.front().utc;
        auto end = series.samples.empty() ? series.events.back().utc : series.samples.back().utc;
        for (int i=0; i<4 && at<=end; ++i) {
            auto info = tz->get_info(at);
            series.offsets.push_back({info.begin,info.end,info.offset,info.abbrev});
            at = info.end;
        }
    } catch (const std::exception&) { series.offsets.clear(); }
#else
    (void)zone;
#endif
}
inline std::string stationClock(const Series& series, Time t, bool local) {
    if (local) for (const auto& o : series.offsets)
        if (o.begin<=t && t<o.end) return std::format("{:%H:%M} {}",t+o.offset,o.label);
    return std::format("{:%H:%M} UTC",t);
}
inline std::string_view stationZone(const Station& s) {
    // Restricted to known U.S. coastal areas. A fixed standard time offset
    // alone cannot identify a zone or its daylight-saving rules.
    const auto [x,y] = s.position;
    if (s.provider == Provider::norway) return "Europe/Oslo";
    if (s.provider == Provider::canada) return {};
    if (x>=-76 && x<=-70 && y>=37 && y<=42) return "America/New_York";
    if (x>=-125 && x<=-117 && y>=32.55 && y<=42) return "America/Los_Angeles";
    return {};
}
}
