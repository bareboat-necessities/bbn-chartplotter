#pragma once
#include "queries.hpp"

namespace bbn::chart {
struct RoutingProfile {
    std::optional<double> lengthMeters, beamMeters, draftMeters, airDraftMeters;
    double minimumUnderKeelClearanceMeters{}, minimumOverheadClearanceMeters{}, minimumLateralClearanceMeters{};
    double minimumTurningRadiusMeters{};
    std::optional<double> cruisingSpeedKnots;
    double horizontalPositionUncertaintyMeters{}, chartPositionUncertaintyMeters{}, depthUncertaintyMeters{},
        heightUncertaintyMeters{}, squatAllowanceMeters{}, motionAllowanceMeters{};
};

enum class RoutingMode { balanced, shortestDistance, fewestTurns };
struct RoutingRequest {
    GeoPosition start, destination;
    std::vector<GeoPosition> via;
    RoutingProfile vessel;
    RoutingMode mode{RoutingMode::balanced};
    unsigned alternatives{1};
};
enum class RouteStatus {
    validatedCandidate,
    conditional,
    incompleteCoverage,
    insufficientEvidence,
    insufficientDepth,
    insufficientHeight,
    insufficientWidth,
    prohibitedPassage,
    noFeasibleRoute,
    missingEnvironmentalData,
    searchLimitReached,
    cancelled,
    failed
};
struct RouteIssue {
    RouteStatus status;
    std::string reason;
    std::optional<FeatureId> feature;
};
struct RouteLeg {
    GeoPosition start, end;
    double distanceNauticalMiles{}, bearingTrue{};
};
struct RouteCandidate {
    std::vector<GeoPosition> waypoints;
    std::vector<RouteLeg> legs;
    double distanceNauticalMiles{}, corridorRadiusMeters{};
    std::optional<double> minimumWaterDepthMeters, minimumUnderKeelClearanceMeters;
};
struct RoutingResult {
    RouteStatus status{RouteStatus::failed};
    std::vector<RouteCandidate> candidates;
    std::vector<RouteIssue> issues;
    std::vector<GeoPosition> gaps;
    std::vector<Source> sources;
    bool hasValidatedRoute() const { return status == RouteStatus::validatedCandidate && !candidates.empty(); }
    const RouteCandidate &preferred() const { return candidates.at(0); }
};
Result<std::vector<GeoPosition>> readRouteGpx(std::string_view);
std::string writeRouteGpx(const RouteCandidate &);
struct RouteGuidance {
    GeoPosition activeWaypoint;
    double bearingTrue{}, desiredTrackTrue{}, distanceMeters{}, crossTrackMeters{}, alongTrackMeters{},
        remainingMeters{}, progress{};
    std::optional<double> velocityMadeGoodKnots;
    std::optional<std::chrono::seconds> timeToWaypoint;
    std::optional<UtcTime> arrivalAtWaypoint;
};
class RoutingTask {
public:
    void cancel() const {
        if (operation)
            operation.value().cancel();
    }
    const Result<Operation> &handle() const { return operation; }
    Result<std::shared_ptr<const RoutingResult>> waitForResult() const;

private:
    friend class Routing;
    Result<Operation> operation;
    std::shared_ptr<RoutingResult> output;
    RoutingTask(Result<Operation> op, std::shared_ptr<RoutingResult> data)
        : operation(std::move(op)), output(std::move(data)) {}
};
class Routing {
public:
    Result<Operation> prepare(GeoBounds) const;
    Result<RouteGuidance> guidance(const RouteCandidate&, std::size_t activeLeg) const;
    Result<void> saveProfile(std::string_view, const RoutingProfile&) const;
    Result<RoutingProfile> profile(std::string_view) const;
    Result<void> saveRoute(std::string_view, const RouteCandidate&) const;
    Result<std::vector<GeoPosition>> loadRoute(std::string_view) const;
    RoutingTask calculate(RoutingRequest) const;
    RoutingTask calculate(GeoPosition, GeoPosition, RoutingProfile) const;
    RoutingTask calculate(GeoPosition, GeoPosition) const;
    RoutingTask calculateTo(GeoPosition) const;
    RoutingTask calculateVia(GeoPosition, std::vector<GeoPosition>, GeoPosition) const;
    RoutingTask validate(std::vector<GeoPosition>, RoutingProfile) const;

private:
    friend class Engine;
    explicit Routing(Engine &owner) : engine(owner) {}
    Engine &engine;
};
} // namespace bbn::chart
