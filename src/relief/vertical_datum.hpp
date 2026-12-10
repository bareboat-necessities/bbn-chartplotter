/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include <compare>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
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

// The zeros of vertical datums at the nodes of a regular geographic grid,
// as heights in the grid's pivot datum. Nodes run west to east within a row
// and rows run north to south.
struct SeparationGrid {
    struct Surface {
        VerticalDatum datum;
        std::vector<float> zero;        // NaN where the surface is undefined.
        std::vector<float> uncertainty; // One standard deviation; NaN when unstated.
        // Nonzero where a tidal surface was carried beyond its model; empty
        // when no node was.
        std::vector<std::uint8_t> continued;
    };

    std::string name;
    VerticalDatum pivot;
    double west{}, south{}, east{}, north{};
    int columns{}, rows{};
    std::vector<Surface> surfaces;
    std::string provenance{}; // Provider, model version and epoch.
};

// Regional grids that give the zero of each datum as a height in one pivot
// datum. Two datums are related only inside a grid that holds both; no
// constant offset stands in for a missing grid.
class VerticalDatumModel {
public:
    VerticalDatumModel();
    // Throws std::invalid_argument for an invalid grid or a repeated name.
    explicit VerticalDatumModel(std::vector<SeparationGrid> grids);
    ~VerticalDatumModel();
    VerticalDatumModel(const VerticalDatumModel&);
    VerticalDatumModel& operator=(const VerticalDatumModel&);
    VerticalDatumModel(VerticalDatumModel&&) noexcept;
    VerticalDatumModel& operator=(VerticalDatumModel&&) noexcept;

    // nullopt when no grid relates the datums at this geographic position.
    // Equal datums are related everywhere with a zero separation.
    [[nodiscard]] std::optional<DatumSeparation> separation(const VerticalDatum& from, const VerticalDatum& to,
                                                            double longitude, double latitude) const;
    // Whether some grid holds both datums and overlaps the geographic box.
    [[nodiscard]] bool relates(const VerticalDatum& from, const VerticalDatum& to, double west, double south,
                               double east, double north) const;
    // True when one model can convert throughout the box, including its
    // corners, without extrapolation or continuing a tidal surface.
    [[nodiscard]] bool covers(const VerticalDatum& from, const VerticalDatum& to, double west, double south,
                              double east, double north) const;
    [[nodiscard]] VerticalDatumModel subset(double west, double south, double east, double north) const;
    [[nodiscard]] VerticalDatumModel withFallback(const VerticalDatumModel& fallback) const;
    // Names every grid with a digest of its contents. Caches built with one
    // model are never reused with another.
    [[nodiscard]] const std::string& identity() const { return identity_; }

private:
    struct Grid;
    void identify();
    std::vector<std::shared_ptr<const Grid>> grids_;
    std::string identity_{"none"};
};

// A manifest declares the original provider, model release, datum IDs and
// epoch of aligned WGS 84 GeoTIFF samples, expressed in metres positive up.
std::shared_ptr<const VerticalDatumModel> loadLocalDatumGrids(const std::filesystem::path& manifest);

} // namespace chart
