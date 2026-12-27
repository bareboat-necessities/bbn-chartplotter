/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "charts/spatial_metadata.hpp"
#include "core/coordinates.hpp"
#include "scheduler/resource_manager.hpp"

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
[[nodiscard]] std::vector<std::size_t> corridorLegs(const NavigationQuery&,std::span<const std::uint8_t>,
                                                     std::stop_token);
[[nodiscard]] bool clearsSpanEnds(const NavigationQuery&, std::span<const std::uint8_t> wkb,
                                   double width, std::stop_token);
// Require the union of qualifying WKB polygons to cover every metric section.
struct CorridorEvidence {
    std::vector<std::span<const std::uint8_t>> coverage, exclusions, depths;
};
[[nodiscard]] bool coversCorridor(const NavigationQuery&, std::span<const CorridorEvidence>, bool requireDepth,
                                  std::stop_token);
[[nodiscard]] NavigationQueryResult queryNavigation(const FeatureStore& store,
    const NavigationQuery& query, std::stop_token stop = {});
// One background query worker uses the existing bounded scheduler. Saturation is reported in issues.
[[nodiscard]] std::future<NavigationQueryResult> queryNavigationAsync(
    std::shared_ptr<const FeatureStore> store, NavigationQuery query, std::stop_token stop = {});

} // namespace chart
