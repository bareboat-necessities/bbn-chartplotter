#pragma once
#include "queries.hpp"
#include <functional>
#include <filesystem>
#include <atomic>

namespace chart_api::chart {
enum class RoutingMode {
    balanced,
    shortestDistance,
    fewestTurns,
    fastestPassage,
    greatestClearance,
    preferredChannels,
    avoidOpeningBridges,
    avoidLocks,
    minimumWaitingTime
};
enum class ProfileOrigin { explicitInput, saved, active, navigation };
struct RoutingProfile {
    std::optional<double> lengthMeters, beamMeters, draftMeters, airDraftMeters;
    double minimumUnderKeelClearanceMeters{}, minimumOverheadClearanceMeters{}, minimumLateralClearanceMeters{};
    double minimumTurningRadiusMeters{};
    std::optional<double> cruisingSpeedKnots;
    double horizontalPositionUncertaintyMeters{}, chartPositionUncertaintyMeters{}, depthUncertaintyMeters{},
        heightUncertaintyMeters{}, squatAllowanceMeters{}, motionAllowanceMeters{};
    // Displayed cross-track error accepted during guidance. Widens the validated
    // corridor by the same distance. Fix error is covered separately by
    // horizontalPositionUncertaintyMeters. Zero leaves only numerical tolerance.
    double crossTrackLimitMeters{};
    bool allowOpeningBridges{}, allowLocks{};
    RoutingMode preferredMode{RoutingMode::balanced};
    bool requireTides{}, requireCurrents{};
    ProfileOrigin origin{ProfileOrigin::explicitInput};
    std::string name{};
    std::int64_t profileId{}, revision{};
    // A mark for each value that the application estimated, in its own order.
    // Stored with the profile. Planning treats all values alike.
    std::uint32_t estimated{};
    bool operator==(const RoutingProfile &) const = default;
};

// Confirmed by the operator for the entire interval, including arrival uncertainty.
// A lock confirmation must cover both gates and the full usable chamber.
struct PassageAccess {
    FeatureId feature;
    double availableWidthMeters{};
    std::optional<double> chamberLengthMeters, minimumSillDepthMeters;
    std::chrono::seconds transitAllowance{};
};
// Certified circular applicability and signed chart-reference offsets from MLLW.
struct TideReference {
    std::string id, provider;
    GeoPosition position;
    double radiusMeters{}, uncertaintyMeters{}, soundingOffsetMeters{};
    std::optional<double> clearanceOffsetMeters;
};
// The supplier certifies this transformation throughout the conditions
// interval and connected geographic disk, including gauge representativeness.
struct GaugeReference {
    LocalDatumOrigin origin;
    std::string gauge, authority;
    GeoPosition centre;
    double radiusMeters{}, offsetMeters{}, uncertaintyMeters{};
};
// Caller-certified bounds applicable throughout the planning region and UTC interval.
// Water levels already include prediction uncertainty, relative to the named references.
struct PassageConditions {
    UtcTime from{}, until{};
    std::string soundingDatum, clearanceDatum;
    std::optional<double> minimumWaterLevelMeters, maximumLevelAtCrossingsMeters;
    std::optional<double> eastCurrentMetersPerSecond, northCurrentMetersPerSecond;
    std::vector<PassageAccess> confirmedOpen;
    std::optional<TideReference> station;
    // A certified local speed through water for this segment.
    std::optional<double> speedThroughWaterKnots{};
    std::optional<GaugeReference> soundingGauge{}, clearanceGauge{};
    double lowLevel() const {
        return *minimumWaterLevelMeters + (soundingGauge ? soundingGauge->offsetMeters - soundingGauge->uncertaintyMeters : 0.);
    }
    double highLevel() const {
        return *maximumLevelAtCrossingsMeters + (clearanceGauge ? clearanceGauge->offsetMeters + clearanceGauge->uncertaintyMeters : 0.);
    }
};
enum class RoutingAlgorithm { astar, dijkstra };
// Certify the complete geodesic capsule at the indicated entry time.
// Invoked on the routing worker. Return unavailable for unverified waters.
using PassageEnvironment = std::function<Result<PassageConditions>(
    GeoPosition, GeoPosition, double radiusMeters, UtcTime, std::stop_token)>;
// Explicit authority to maintain station at this waypoint. The supplier
// certifies the entire disk, current, traffic and local operating rules.
struct HoldingOption {
    GeoPosition waypoint;
    double radiusMeters{};
    UtcTime from{}, until{};
    std::chrono::seconds delay{};
    std::string authority;
};
struct RoutingRequest {
    GeoPosition start, destination;
    std::vector<GeoPosition> via;
    RoutingProfile vessel;
    RoutingMode mode{RoutingMode::balanced};
    RoutingDataPolicy dataPolicy{RoutingDataPolicy::allAvailable};
    bool acceptNoaaAgreement{};
    unsigned alternatives{1};
    RoutingAlgorithm algorithm{RoutingAlgorithm::astar};
    std::optional<UtcTime> departure;
    bool accountForTides{}, accountForCurrents{};
    std::optional<PassageConditions> conditions;
    double turnPenaltyMeters{5}, clearanceWeight{.20}, durationWeight{.25};
    unsigned edgeBudget{500000};
    PassageEnvironment environment{};
    // Certified upper bound on additional lateness at any crossing.
    std::chrono::seconds arrivalUncertainty{};
    // findDepartureWindows samples up to 24 independent departure times.
    unsigned departureSamples{1};
    std::chrono::seconds departureStep{std::chrono::minutes(30)};
    // Shared with external forecast providers. Increment on revision.
    std::shared_ptr<const std::atomic<std::uint64_t>> forecastRevision{};
    // Up to eight independent single-stop alternatives, in addition to no wait.
    std::vector<HoldingOption> holdingOptions{};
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
    std::optional<std::size_t> leg{};
    std::optional<GeoPosition> position{};
    std::optional<Source> chart{};
    std::optional<double> requiredMeters{}, availableMeters{}, uncertaintyMeters{};
    std::string datum{};
    // Name and note of the feature in the words of the chart.
    std::string name{}, note{};
    // For a required position the limiting feature can be off the centreline.
    std::optional<double> endpointRadiusMeters{}, featureDistanceMeters{};
};

struct RouteLeg {
    GeoPosition start, end;
    double distanceNauticalMiles{}, bearingTrue{};
    std::optional<double> minimumChartedDepthMeters, minimumAvailableDepthMeters, minimumUnderKeelClearanceMeters,
        minimumOverheadClearanceMeters, minimumPassageWidthMeters;
    std::vector<Source> sources;
    Coverage coverage{Coverage::unknown};
    std::optional<double> speedOverGroundKnots;
    std::optional<UtcTime> estimatedArrival;
    std::chrono::seconds transitAllowance{};
    std::vector<FeatureId> operatingPassages{};
    std::optional<HoldingOption> waitAfterArrival{};
};
struct OverheadPassage {
    FeatureId feature;
    double availableHeightMeters;
    std::optional<double> widthMeters;
    std::string clearanceDatum;
    bool openingRequired{};
};
struct DepartureWindow {
    UtcTime earliest, latest;
};
struct PassageWindow {
    UtcTime earliestDeparture, latestDeparture, estimatedArrival;
    std::chrono::seconds expectedDuration{}, transitAllowance{}, arrivalUncertainty{};
    std::optional<double> minimumUnderKeelClearanceMeters, minimumOverheadClearanceMeters;
    std::vector<std::size_t> limitingLegs;
    std::chrono::seconds expectedWaiting{};
};
// Observations of smaller scale charts that a larger scale chart replaces.
struct OverviewReplacement {
    Source detailedChart;
    std::vector<FeatureId> features;
};
struct RouteCandidate {
    RoutingRequest intent{};
    std::optional<std::uint64_t> forecastGeneration{};
    std::optional<PassageWindow> passageWindow() const;
    std::vector<PassageConditions> legConditions{};
    // Metric capsules, including longitudinal end extensions and bounded turn chords.
    std::vector<GeoPosition> sweepAxis{};
    std::vector<double> sweepRadiiMeters{};
    RouteId id{};
    std::shared_ptr<const detail::EvidenceRevision> revision;
    RoutingProfile vessel;
    std::vector<GeoPosition> via;
    RoutingDataPolicy dataPolicy{RoutingDataPolicy::allAvailable};
    std::optional<DepartureWindow> departureWindow;
    std::vector<GeoPosition> waypoints;
    std::vector<RouteLeg> legs;
    double distanceNauticalMiles{}, corridorRadiusMeters{};
    std::optional<double> minimumWaterDepthMeters, minimumUnderKeelClearanceMeters;
    std::optional<std::chrono::seconds> duration;
    std::optional<UtcTime> estimatedArrival;
    std::optional<PassageConditions> assumptions;
    std::vector<OverheadPassage> crossings;
    std::vector<PassageAccess> locks;
    std::optional<double> minimumOverheadClearanceMeters;
    std::vector<Source> sources;
    std::vector<OverviewReplacement> overviewReplacements;
    // Charted rules and notes along the passage. The navigator has to read
    // them. They do not close the water, so they do not reject the route.
    std::vector<RouteIssue> advisories{};
};
struct RoutingStatistics {
    std::size_t visibilityTests{}, regions{}, validationPasses{};
    std::chrono::milliseconds elapsed{};
    std::size_t searchExpansions{};
};
// Water near a required position that the vessel cannot use, such as a berth.
struct NearbyWater {
    std::size_t point{}; // Departure is 0, then the via points and the destination.
    GeoPosition position;
    double distanceMeters{};
};
struct RoutingResult {
    RoutingStatistics statistics;
    RouteStatus status{RouteStatus::failed};
    std::vector<RouteCandidate> candidates;
    std::vector<RouteIssue> issues;
    std::vector<GeoPosition> gaps;
    std::vector<Source> sources;
    // Set when a required position fails its own check.
    std::vector<NearbyWater> nearbyWater;
    // Display only on a failed calculation. The sketch has no route ID,
    // surveyed corridor or clearance assessment. Never use for guidance.
    std::vector<GeoPosition> unverifiedSketch{};
    bool hasValidatedRoute() const { return status == RouteStatus::validatedCandidate && !candidates.empty(); }
    const RouteCandidate &preferred() const { return candidates.at(0); }
};
Result<std::vector<GeoPosition>> readRouteGpx(std::string_view);
std::string writeRouteGpx(const RouteCandidate &);
struct RouteValidityChanged {
    RouteId route;
    RouteValidity previous, current;
};
struct RouteProgress {
    RouteValidity validity{RouteValidity::positionUnavailable};
    bool offRoute{}, recalculateSuggested{};
    std::optional<std::size_t> nextLeg;
    std::optional<UtcTime> estimatedArrival;
    std::optional<double> minimumUnderKeelClearanceMeters, minimumOverheadClearanceMeters;
    std::vector<FeatureId> upcomingPassages;
};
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
    // Nonblocking. An accepted operation returns invalidState while pending.
    Result<std::shared_ptr<const RoutingResult>> result() const;
    Result<std::shared_ptr<const RoutingResult>> waitForResult() const;

private:
    friend class Routing;
    Result<Operation> operation;
    std::shared_ptr<RoutingResult> output;
    RoutingTask(Result<Operation> op, std::shared_ptr<RoutingResult> data)
        : operation(std::move(op)), output(std::move(data)) {}
};
struct RoutingIndexStatus {
    std::uintmax_t bytes{};
    std::int64_t outlines{}, triangles{};
};
struct RoutingEstimate {
    double directNauticalMiles, corridorRadiusMeters;
    std::optional<std::chrono::seconds> stillWaterDuration;
};
struct RouteSurvey {
    Coverage coverage{Coverage::unknown};
    bool continuousChartedDepth{};
    std::vector<Source> sources;
    std::vector<GeoPosition> gaps;
    std::vector<RouteIssue> issues;
    std::vector<OverviewReplacement> overviewReplacements;
};
struct RoutePoint {
    GeoPosition position;
    std::uint64_t id{};
    std::string name{}, symbol{}, mark{};
    double arrivalRadiusMeters{25};
    bool generated{}, stop{};
    bool operator==(const RoutePoint&) const = default;
};
struct RouteDraft {
    std::string name;
    std::vector<RoutePoint> points;
    bool operator==(const RouteDraft&) const = default;
};
enum class DraftRevision : std::int64_t {};
struct SavedDraft {
    RouteDraft draft;
    DraftRevision revision;
};
struct GpxDocument {
    RouteDraft route;
    std::vector<RoutePoint> marks;
    // GPX route description. Never used as chart evidence or validation.
    std::string routeDescription{};
};
std::string gpxPassageNotes(const RouteCandidate&);
Result<GpxDocument> readGpx(std::string_view);
std::string writeGpx(const GpxDocument&);
// Publish only a complete, importable file, without replacing an existing destination.
Result<void> exportGpx(const std::filesystem::path&, const GpxDocument&);

class RouteEditor {
public:
    using Points = std::vector<GeoPosition>;
    const Points &points() const { return coordinates; }
    const RouteDraft &draft() const { return current; }
    Result<void> apply(RouteDraft);
    Result<void> move(std::size_t, GeoPosition);
    Result<void> reorder(std::size_t from, std::size_t to);
    Result<RouteDraft> splitDraft(std::size_t);
    Result<void> append(const RouteDraft&);
    // Replace unpinned bends only. Required points must match in order.
    Result<void> accept(std::span<const GeoPosition>, std::optional<std::size_t> leg = {});
    Result<void> replace(Points);
    Result<void> insert(std::size_t, GeoPosition);
    Result<void> erase(std::size_t);
    Result<void> reverse();
    Result<Points> split(std::size_t);
    Result<void> join(std::span<const GeoPosition>);
    bool undo();
    bool redo();

private:
    void refresh();
    Points coordinates;
    RouteDraft current;
    std::vector<RouteDraft> past, future;
    std::uint64_t nextId{1};
};
struct SavedPassage {
    std::vector<GeoPosition> points;
    std::vector<Source> sources;
    std::optional<double> minimumDepthMeters, minimumUnderKeelClearanceMeters, minimumOverheadClearanceMeters;
    std::optional<std::size_t> activeLeg;
};
// Pure projection for playback and planning. Does not establish chart validity.
RouteNavigationState projectRoute(const RouteCandidate&, std::size_t leg, const NavigationSnapshot&, UtcTime);

class Routing {
public:
    // Only a validated result retained by this engine can be activated.
    Result<void> startGuidance(RouteId, std::size_t leg = 0, RouteDraft labels = {}, double warningMeters = 25);
    Result<void> suspendGuidance();
    Result<void> resumeGuidance();
    // Pass the activation revision and leg from the snapshot the operator reviewed.
    Result<void> confirmNextLeg(std::uint64_t revision, std::size_t leg);
    void stopGuidance();
    Result<RoutingEstimate> estimate(const RoutingRequest &) const;
    Result<QueryTask<RouteSurvey>> coverage(RoutingRequest) const;
    Result<QueryTask<RouteSurvey>> requiredData(RoutingRequest) const;
    RoutingTask reachableArea(GeoPosition, RoutingProfile, double rangeNauticalMiles = 1,
                              unsigned directions = 16) const;
    // Omit the revision to create a draft. Replacements require the last observed version.
    Result<DraftRevision> saveDraft(const RouteDraft&, std::optional<DraftRevision> expected = {}) const;
    Result<SavedDraft> draft(std::string_view) const;
    Result<std::vector<std::string>> drafts() const;
    Result<DraftRevision> renameDraft(std::string_view, std::string_view, DraftRevision) const;
    Result<DraftRevision> duplicateDraft(std::string_view, std::string_view, DraftRevision) const;
    Result<void> deleteDraft(std::string_view, DraftRevision) const;
    Result<void> importMarks(std::span<const RoutePoint>) const;
    Result<std::vector<RoutePoint>> marks() const;
    Result<void> saveMark(const RoutePoint&) const;
    Result<void> deleteMark(std::string_view) const;
    Result<void> saveWaypoint(std::string_view, GeoPosition) const;
    Result<GeoPosition> waypoint(std::string_view) const;
    Result<std::vector<std::string>> profiles() const;
    RoutingTask alternatives(RoutingRequest) const;
    RoutingTask recalculate(const RouteCandidate &, GeoPosition currentPosition) const;
    RoutingTask findDepartureWindows(RoutingRequest, std::vector<PassageConditions> intervals = {}) const;
    Result<RouteLeg> inspectSegment(RouteId, std::size_t segment) const;
    Result<std::vector<RouteIssue>> explainFailure(OperationId) const;
    Result<Operation> prepare(GeoBounds) const;
    // Prepare the bounding box of a radius up to 500 NM, centered within 85° of the equator.
    Result<Operation> prepareRadius(GeoPosition center, double nauticalMiles) const;
    Result<Operation> prepareCached() const;
    Result<RoutingIndexStatus> indexStatus(bool verify = false) const;
    Result<void> setActiveProfile(std::string_view) const;
    Result<void> setActiveProfile(const RoutingProfile &) const;
    Result<void> clearActiveProfile() const;
    Result<void> deleteProfile(std::string_view) const;
    Result<RoutingProfile> activeProfile() const;
    Result<RoutingProfile> effectiveProfile() const;
    RouteValidity validityAt(const RouteCandidate &, UtcTime) const;
    RouteValidity validity(const RouteCandidate &r) const { return validityAt(r, std::chrono::system_clock::now()); }
    bool canStart(const RouteCandidate &r, UtcTime t) const { return validityAt(r, t) == RouteValidity::current; }
    RouteValidity remainingValidityAt(const RouteCandidate &, std::size_t, GeoPosition, UtcTime) const;
    RoutingTask validateRemaining(const RouteCandidate &, std::size_t, GeoPosition, UtcTime) const;
    RoutingTask revalidate(const RouteCandidate &, UtcTime) const;
    RoutingTask recalculate(const RouteCandidate &, GeoPosition, std::size_t activeLeg, UtcTime,
                            std::optional<PassageConditions> refreshed = {}) const;
    bool needsRevalidation(const RouteCandidate &) const;
    Result<RouteProgress> monitor(const RouteCandidate &, std::size_t activeLeg, UtcTime,
                                  std::optional<RouteValidity> previous = {}) const;
    Result<RouteGuidance> guidance(const RouteCandidate &, std::size_t activeLeg) const;
    Result<void> saveProfile(std::string_view, const RoutingProfile &) const;
    Result<RoutingProfile> profile(std::string_view) const;
    Result<void> savePlan(std::string_view, const RoutingResult &) const;
    Result<std::vector<SavedPassage>> loadPlan(std::string_view) const;
    Result<void> saveSession(std::string_view, const RouteCandidate &, std::size_t activeLeg) const;
    Result<void> saveRoute(std::string_view, const RouteCandidate &) const;
    Result<std::vector<GeoPosition>> loadRoute(std::string_view) const;
    RoutingTask calculate(RoutingRequest) const;
    RoutingTask calculate(GeoPosition, GeoPosition, RoutingProfile) const;
    RoutingTask calculate(GeoPosition, GeoPosition) const;
    RoutingTask calculateTo(GeoPosition) const;
    RoutingTask calculateVia(GeoPosition, std::vector<GeoPosition>, GeoPosition) const;
    RoutingTask validatePassage(std::vector<GeoPosition>, RoutingRequest) const;
    RoutingTask validate(std::vector<GeoPosition>, RoutingProfile) const;

private:
    friend class Engine;
    friend class Navigation;
    struct Tracker;
    std::shared_ptr<Tracker> tracker;
    void refreshTrack(bool checkEvidence = false);
    void shutdownTracker();
    Result<void> transition(RouteTransition, std::uint64_t revision = 0, std::size_t leg = 0);
    Result<std::shared_ptr<const RouteCandidate>> candidate(RouteId) const;
    explicit Routing(Engine &);
    Result<QueryTask<RouteSurvey>> survey(RoutingRequest, bool evaluate) const;
    static RoutingResult evaluateItinerary(Queries &, const RoutingRequest &, const std::vector<GeoPosition> &,
                                           std::stop_token);
    static RoutingResult evaluateSchedule(Queries &, const RoutingRequest &, const std::vector<GeoPosition> &,
                                          std::stop_token, const HoldingOption *);
    static Result<void> resolveTide(const Queries &, RoutingRequest &, std::stop_token);
    Result<void> resolveProfile(RoutingRequest &) const;
    RouteValidity evidenceValidity(const RouteCandidate &) const;
    Result<void> storeProfile(std::string_view, const RoutingProfile &, bool activate) const;
    struct History;
    static std::shared_ptr<History> makeHistory();
    std::shared_ptr<History> history;
    RoutingTask track(Result<Operation>, std::shared_ptr<RoutingResult>) const;
    Engine &engine;
};
} // namespace chart_api::chart
