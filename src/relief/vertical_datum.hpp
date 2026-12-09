/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include <compare>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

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
    [[nodiscard]] static VerticalDatum navd88() { return {"NAVD88"}; }
    [[nodiscard]] static VerticalDatum egm2008() { return {"EGM2008"}; }

    [[nodiscard]] bool known() const;
    // A short name for reports, e.g. "MLLW", "NAVD 88" or "unknown datum".
    [[nodiscard]] std::string name() const;

    bool operator==(const VerticalDatum&) const = default;
    auto operator<=>(const VerticalDatum&) const = default;
};

// Adding meters to an elevation in the source datum expresses it in the
// target datum: z_target = z_source + meters.
struct DatumSeparation {
    double meters{};
    // One standard deviation in metres; NaN when the model states none.
    double uncertainty{};
    // A tidal datum surface carried beyond the water its model covers, so a
    // land elevation can share a chart datum frame. Not a tidal datum there.
    bool continued{};
};

// Regional grids that give the zero of each datum as a height in one pivot
// datum. Two datums are related only inside a grid that holds both; no
// constant offset stands in for a missing grid.
class VerticalDatumModel {
public:
    VerticalDatumModel();
    ~VerticalDatumModel();
    VerticalDatumModel(const VerticalDatumModel&);
    VerticalDatumModel& operator=(const VerticalDatumModel&);
    VerticalDatumModel(VerticalDatumModel&&) noexcept;
    VerticalDatumModel& operator=(VerticalDatumModel&&) noexcept;

    // Reads BBN-VERTICAL-SEPARATION-GRID text (see docs/vertical-datums.md).
    // Throws std::runtime_error for malformed or overlapping grids.
    [[nodiscard]] static VerticalDatumModel parse(std::span<const std::string_view> grids);
    // The NOAA VDatum grids built into the chartplotter.
    [[nodiscard]] static const VerticalDatumModel& standard();

    // nullopt when no grid relates the datums at this geographic position.
    // Equal datums are related everywhere with a zero separation.
    [[nodiscard]] std::optional<DatumSeparation> separation(const VerticalDatum& from, const VerticalDatum& to,
                                                            double longitude, double latitude) const;
    // Whether some grid holds both datums and overlaps the geographic box.
    [[nodiscard]] bool relates(const VerticalDatum& from, const VerticalDatum& to, double west, double south,
                               double east, double north) const;
    // Names every grid, its model version and a digest of its contents.
    // Caches built with one model are never reused with another.
    [[nodiscard]] const std::string& identity() const { return identity_; }

    struct Region {
        std::string name;
        std::string title;
        std::string model;
        std::string version;
        std::string pivot;
        double west{}, south{}, east{}, north{};
        int columns{}, rows{};
        std::vector<std::string> datums;
        std::size_t continuedNodes{};
    };
    [[nodiscard]] std::vector<Region> regions() const;

private:
    struct Grid;
    std::vector<std::shared_ptr<const Grid>> grids_;
    std::string identity_{"none"};
};

} // namespace chart
