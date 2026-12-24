/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include <compare>
#include <string>
#include <string_view>

namespace chart {

// A vertical reference surface. Elevations are metres, positive up, above
// its zero. The id is stable text kept in caches and reports:
//   S57:<VERDAT>      an S-57 sounding or height datum, e.g. S57:12 for MLLW
//   NAVD88            North American Vertical Datum of 1988
//   EGM2008           heights above the EGM2008 geoid
//   unknown:<source>  a source whose datum is not documented
// An unknown datum equals only itself: data from one undocumented source is
// never taken to share the datum of another.
struct VerticalDatum {
    std::string id;

    [[nodiscard]] static VerticalDatum unknown(std::string_view source);
    // An S-57 VERDAT code. Codes outside the S-57 list give unknown(source).
    [[nodiscard]] static VerticalDatum s57(long verdat, std::string_view source);
    [[nodiscard]] static VerticalDatum mllw() { return {"S57:12"}; }
    [[nodiscard]] static VerticalDatum mlw() { return {"S57:5"}; }
    [[nodiscard]] static VerticalDatum lat() { return {"S57:23"}; }
    [[nodiscard]] static VerticalDatum msl() { return {"S57:3"}; }
    [[nodiscard]] static VerticalDatum navd88() { return {"NAVD88"}; }
    [[nodiscard]] static VerticalDatum egm96() { return {"EGM96"}; }
    [[nodiscard]] static VerticalDatum egm2008() { return {"EGM2008"}; }
    [[nodiscard]] static VerticalDatum regional(std::string_view identifier);

    [[nodiscard]] bool known() const;
    // A short name for reports, e.g. "MLLW", "NAVD 88" or "unknown datum".
    [[nodiscard]] std::string name() const;

    bool operator==(const VerticalDatum&) const = default;
    auto operator<=>(const VerticalDatum&) const = default;
};

// A label for a datum as a chart encodes it. S-57 VERDAT codes give their short
// name and other codes stay visible as "datum 31". Text is returned unchanged.
[[nodiscard]] std::string chartDatumName(std::string_view encoded);

} // namespace chart
