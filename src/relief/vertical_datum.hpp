/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include <compare>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <stop_token>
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
    [[nodiscard]] static VerticalDatum mllw() { return {"S57:12"}; }
    [[nodiscard]] static VerticalDatum mlw() { return {"S57:5"}; }
    [[nodiscard]] static VerticalDatum lat() { return {"S57:23"}; }
    [[nodiscard]] static VerticalDatum msl() { return {"S57:3"}; }
    [[nodiscard]] static VerticalDatum navd88() { return {"NAVD88"}; }
    [[nodiscard]] static VerticalDatum egm96() { return {"EGM96"}; }
    [[nodiscard]] static VerticalDatum egm2008() { return {"EGM2008"}; }
    [[nodiscard]] static VerticalDatum ellipsoidal(std::string_view realization);
    [[nodiscard]] static VerticalDatum regional(std::string_view identifier);
    [[nodiscard]] static VerticalDatum local(std::string_view identifier);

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
    double uncertainty{std::numeric_limits<double>::quiet_NaN()};
    // A tidal datum surface carried beyond the water its model covers, so a
    // land elevation can share a chart datum frame. Not a tidal datum there.
    bool continued{};
};

struct DatumArea {
    double west{}, south{}, east{}, north{};
};

struct DatumTransformRequest {
    VerticalDatum source;
    VerticalDatum destination;
    double longitude{}, latitude{}; // Geographic coordinates in horizontalFrame, in degrees.
    std::string horizontalFrame{"WGS84"};
    std::optional<double> sourceEpoch; // Decimal reference epochs, when known.
    std::optional<double> destinationEpoch;
    std::optional<double> maximumUncertainty; // Metres, one standard deviation.
    bool allowContinued{}; // Inland continuation is only suitable for visualization.
    bool allowNetwork{true};
    std::function<bool(std::string_view)> permitsLicense; // Empty uses providers configured by the caller.
    std::stop_token stop;
};

enum class DatumAvailability {
    available, invalidRequest, unknownDatum, unsupportedPair, outsideCoverage, incompatibleFrame,
    incompatibleEpoch, accuracyUnavailable, licenseRestricted, offlineMiss, providerError, cancelled
};

enum class DatumInterpolation { none, model, bilinear, continued };

struct DatumTransformResult {
    DatumAvailability availability{DatumAvailability::unsupportedPair};
    std::optional<DatumSeparation> separation;
    std::string provider;
    std::string modelVersion;
    std::string modelEpoch;
    std::optional<double> sourceEpoch;
    std::optional<double> destinationEpoch;
    // Model's geographic extent when advertised. An extent alone does not promise validity throughout it.
    std::optional<DatumArea> coverage;
    DatumInterpolation interpolation{DatumInterpolation::none};
    std::string provenance;
    std::string license;
    std::string detail;

    [[nodiscard]] bool available() const { return availability == DatumAvailability::available && separation.has_value(); }
};

enum class DatumProviderTier { local, persistentCache, online };

class VerticalDatumProvider {
public:
    virtual ~VerticalDatumProvider() = default;
    [[nodiscard]] virtual DatumProviderTier tier() const = 0;
    // Report metadata for the actual model used. Online providers must honor
    // allowNetwork=false and may return an exact cached result in that case.
    [[nodiscard]] virtual DatumTransformResult transform(const DatumTransformRequest& request) const = 0;
};

class VerticalDatumService {
public:
    explicit VerticalDatumService(std::vector<std::shared_ptr<const VerticalDatumProvider>> providers);
    [[nodiscard]] DatumTransformResult transform(const DatumTransformRequest& request) const;

private:
    std::vector<std::shared_ptr<const VerticalDatumProvider>> providers_;
};

class ResourceManager;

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
    std::string provenance{};
    std::string provider{"local grid"};
    std::string modelVersion{};
    std::string modelEpoch{};
    std::string license{};
    std::string horizontalFrame{"WGS84"};
    std::optional<double> referenceEpoch{};
    DatumInterpolation nodeInterpolation{DatumInterpolation::none};
};

// Regional grids that give the zero of each datum as a height in one pivot
// datum. Two datums are related only inside a grid that holds both; no
// constant offset stands in for a missing grid.
class VerticalDatumModel : public VerticalDatumProvider {
public:
    VerticalDatumModel();
    // Throws std::invalid_argument for an invalid grid or a repeated name.
    explicit VerticalDatumModel(std::vector<SeparationGrid> grids, std::shared_ptr<ResourceManager> resources = {},
                                DatumProviderTier tier = DatumProviderTier::local);
    ~VerticalDatumModel();
    VerticalDatumModel(const VerticalDatumModel&);
    VerticalDatumModel& operator=(const VerticalDatumModel&);
    VerticalDatumModel(VerticalDatumModel&&) noexcept;
    VerticalDatumModel& operator=(VerticalDatumModel&&) noexcept;

    // nullopt when no grid relates the datums at this geographic position.
    // Equal datums are related everywhere with a zero separation.
    [[nodiscard]] std::optional<DatumSeparation> separation(const VerticalDatum& from, const VerticalDatum& to,
                                                            double longitude, double latitude) const;
    [[nodiscard]] DatumProviderTier tier() const override { return tier_; }
    [[nodiscard]] DatumTransformResult transform(const DatumTransformRequest& request) const override;
    // Whether some grid holds both datums and overlaps the geographic box.
    [[nodiscard]] bool relates(const VerticalDatum& from, const VerticalDatum& to, double west, double south,
                               double east, double north) const;
    // True when one model can convert throughout the box, including its
    // corners, without extrapolation or continuing a tidal surface.
    [[nodiscard]] bool covers(const VerticalDatum& from, const VerticalDatum& to, double west, double south,
                              double east, double north) const;
    // A stable physical frame every supplied datum can reach over the full
    // area. Prefer global and regional geodetic references before chart datums.
    [[nodiscard]] std::optional<VerticalDatum> commonFrame(std::span<const VerticalDatum> sources,
                                                            DatumArea area) const;
    [[nodiscard]] VerticalDatumModel subset(double west, double south, double east, double north) const;
    [[nodiscard]] VerticalDatumModel withFallback(const VerticalDatumModel& fallback) const;
    // Names every grid with a digest of its contents. Caches built with one
    // model are never reused with another.
    [[nodiscard]] const std::string& identity() const { return identity_; }

private:
    friend std::shared_ptr<const VerticalDatumModel> loadLocalDatumGrids(
        const std::filesystem::path&, std::shared_ptr<ResourceManager>);
    struct Grid;
    void finishGrids();
    void identify();
    std::vector<std::shared_ptr<const Grid>> grids_;
    std::string identity_{"none"};
    DatumProviderTier tier_{DatumProviderTier::local};
};

// A manifest declares the original provider, model release, datum IDs and
// epoch of aligned WGS 84 GeoTIFF samples, expressed in metres positive up.
std::shared_ptr<const VerticalDatumModel> loadLocalDatumGrids(const std::filesystem::path& manifest,
                                                             std::shared_ptr<ResourceManager> resources = {});

namespace datum_detail {
// Common request checks and postconditions used by independently callable providers.
[[nodiscard]] DatumTransformResult failure(DatumAvailability availability, std::string detail);
[[nodiscard]] std::optional<DatumTransformResult> initialResult(const DatumTransformRequest& request);
[[nodiscard]] DatumTransformResult checkResult(const DatumTransformRequest& request, DatumTransformResult result);
} // namespace datum_detail

} // namespace chart
