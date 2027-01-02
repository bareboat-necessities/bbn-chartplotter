/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "charts/spatial_metadata.hpp"
#include "core/coordinates.hpp"
#include "scheduler/resource_manager.hpp"

#include <functional>
#include <future>

namespace chart {

enum class NavigationQueryKind { point, polyline, polygon, corridor, nearest };
enum class NavigationCoverageStatus { covered, partial, uncovered, unknown };
enum class NavigationQueryIssue {
    cancelled, candidateLimit, resultLimit, catalogueChanged, invalidGeometry,
    incompleteModel, coverageGap, uncertainCoverage, incompleteAttributes, resourcePressure,
    coverageCandidateLimit, queryQueueUnavailable, metricProjectionLimit, cursorScopeMismatch
};

// Targeted queries preserve the same geometry predicates. Only the full
// query resolves every attribute. Nearby and shore searches use a separate
// point query for coverage and leave their own coverage unknown.
enum class NavigationSubset { full, coverage, areas, nearbyDepth, shore, barriers, waterPath };

// Which features to resolve metadata for. With values, only for those with a
// charted value. Metadata over its working limits then leaves the values of
// that feature uncertain and the rest of the answer complete.
enum class NavigationMetadata { every, values };

struct NavigationQuery {
    NavigationQueryKind kind{NavigationQueryKind::point};
    std::vector<GeoPoint> points;
    std::vector<std::vector<GeoPoint>> holes;
    // Corridor distance on each side of the route, or maximum nearest-search distance.
    double radiusMetres{};
    // Optional per-segment overrides for an independently validated swept path.
    std::vector<double> segmentRadii{};
    // Optional threshold applied independently to each charted depth area in
    // metres. The reported depth and threshold comparison retain that datum.
    std::optional<double> shallowDepthMetres;
    std::string featureClass;
    std::size_t limit{100};
    std::size_t candidateLimit{100'000};
    // Continue the same geometry and filters. Start at an empty cursor after
    // a scope or catalogue change. Page sizes may vary between requests.
    std::optional<SpatialQueryCursor> cursor;
    std::shared_ptr<ResourceManager> resources;
    NavigationSubset subset{NavigationSubset::full};
    NavigationMetadata metadata{NavigationMetadata::every};
};

enum class ChartedValueKind {
    sounding, depthAreaLimits, depthContour, leastDepth, reportedDepth, clearanceAtUnknownLeastDepth,
    verticalClearance, unknownDepth
};

enum class NavigationFeatureRole {
    land, dryingArea, depthArea, shallowDepthArea, underwaterDanger, restrictedArea, prohibitedArea, overhead,
    trafficSeparation, anchorage, quality, datum, other
};

enum class NavigationDepthStatus { unknown, chartedValues, incomplete };

struct ChartedValue {
    ChartedValueKind kind;
    std::optional<double> value;
    std::optional<double> upperValue;
    std::optional<GeoPoint> position;
    std::string datum;
    std::string units;
    std::string sourceAttribute;
    bool datumIsDatasetDefault{};
    bool uncertain{};
    // Individual sounding metadata at its exact encoded coordinate.
    std::optional<SpatialMetadata> metadata;
};

// The depths and clearances in the attributes of a record. The soundings in its
// geometry are left out. Datum and units are empty, as the chart gives them.
[[nodiscard]] std::vector<ChartedValue> chartedValues(const FeatureSearchResult& feature, const ChartFeature& record);

struct NavigationMetadataRegion {
    // ISO WKB of the applicable part of the query/feature intersection.
    std::vector<std::uint8_t> geometry;
    SpatialMetadata metadata;
};

struct NavigationMatch {
    FeatureSearchResult feature;
    StoredDatasetMetadata dataset;
    ChartFeature record;
    std::vector<ResolvedFeatureLink> links;
    std::vector<ChartedValue> chartedValues;
    std::vector<NavigationFeatureRole> roles;
    std::optional<GeoPoint> nearestPoint;
    std::optional<double> distanceMetres;
    ResourceReservation reservation;
    std::vector<NavigationMetadataRegion> metadataRegions;
};

struct NavigationQueryResult {
    std::vector<NavigationMatch> matches;
    // Finest compilation scale first. All intersecting source observations are retained.
    std::vector<StoredDatasetMetadata> coverageSources;
    // Representative WGS84 positions for uncovered parts of the query shape.
    std::vector<GeoPoint> coverageGaps;
    NavigationCoverageStatus coverage{NavigationCoverageStatus::unknown};
    // Describes the returned observations, regardless of the coverage status.
    NavigationDepthStatus depth{NavigationDepthStatus::unknown};
    std::vector<NavigationQueryIssue> issues;
    std::optional<SpatialQueryCursor> next;

    [[nodiscard]] bool complete() const { return issues.empty(); }
};

// Indexed WGS84 analysis independent of viewport, portrayal and relief.
// Results retain their source observations, datums and quality attributes.
[[nodiscard]] bool fitsCorridorBudget(std::span<const GeoPoint>);
[[nodiscard]] bool clearsSpanEnds(const NavigationQuery&, std::span<const std::uint8_t> wkb,
                                   double width, std::stop_token);
// Require the union of qualifying WKB polygons to cover every metric section.
struct CorridorEvidence {
    std::vector<std::span<const std::uint8_t>> coverage, exclusions, depths;
};
[[nodiscard]] bool coversCorridor(const NavigationQuery&, std::span<const CorridorEvidence>, bool requireDepth,
                                  std::stop_token);
// One chart as evidence for the best scale rule. Its detail is the covered
// part that has a depth area and an assessed survey quality.
struct ChartDetail {
    CorridorEvidence evidence;
    std::vector<std::span<const std::uint8_t>> quality;
    // Larger scale charts that decide where their detail reaches.
    std::vector<std::size_t> finer;
};
// The metric sections of a corridor, for repeated tests against many charted
// features. Only the part of a geometry near a section is projected.
class CorridorSections {
public:
    explicit CorridorSections(const NavigationQuery&, std::stop_token = {});
    ~CorridorSections();
    // Legs whose section touches the geometry.
    [[nodiscard]] std::vector<std::size_t> legs(std::span<const std::uint8_t> wkb) const;
    // Where the geometry first comes within the corridor, on its axis.
    [[nodiscard]] std::optional<GeoPoint> contact(std::span<const std::uint8_t> wkb) const;
    // Optionally find a place in every leg that has a gap.
    [[nodiscard]] bool covers(std::span<const CorridorEvidence>, bool requireDepth,
                              std::vector<GeoPoint>* gaps = nullptr) const;
    // Charts that supply the detail for an observation of the given chart.
    // Empty if a touched part of the corridor lies outside that detail.
    [[nodiscard]] std::vector<std::size_t> replacedBy(std::size_t chart, std::span<const std::uint8_t> wkb) const;
    void setDetail(std::vector<ChartDetail>);

private:
    struct State;
    std::unique_ptr<State> state;
};
// Smallest distance in metres between two charted geometries. Empty if
// either cannot be projected near the first one.
[[nodiscard]] std::optional<double> separation(std::span<const std::uint8_t>, std::span<const std::uint8_t>);
// Visit the depth areas, land, structures, dangers and regulated areas within an
// extent, with the values as encoded and the reference levels of the dataset. It
// does not resolve metadata, links or coverage, so it can only guide a proposal.
// Several workers call the visitor concurrently. Returns false if the scan could not be completed.
[[nodiscard]] bool visitOutlines(const FeatureStore& store, FeatureQueryExtent extent,
    const std::function<void(const NavigationMatch&)>& visitor, std::stop_token stop = {},
    unsigned workers = 1, const FeatureStore::RecordFilter& wanted = {});
// Only independent, unbudgeted routing metadata groups can run concurrently.
[[nodiscard]] NavigationQueryResult queryNavigation(const FeatureStore& store,
    const NavigationQuery& query, std::stop_token stop = {}, unsigned workers = 1);
// One background query worker uses the existing bounded scheduler. Saturation is reported in issues.
[[nodiscard]] std::future<NavigationQueryResult> queryNavigationAsync(
    std::shared_ptr<const FeatureStore> store, NavigationQuery query, std::stop_token stop = {});

} // namespace chart
