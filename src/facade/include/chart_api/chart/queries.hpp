#pragma once
#include "common.hpp"
#include "navigation.hpp"
#include "operation.hpp"
#include "view.hpp"
#include <functional>
#include <span>
#include <vector>
namespace chart_api::chart {
namespace detail {
struct Scene;
struct Pin;
struct QueryState;
struct EvidenceRevision;
} // namespace detail
class Engine;
enum class RoutingDataPolicy { installedOnly, localCacheOnly, allAvailable, acquireMissing, refreshAndAcquire };
enum class Coverage { covered, partial, uncovered, unknown };
enum class DepthKind {
    sounding,
    area,
    contour,
    leastDepth,
    reportedDepth,
    clearance,
    verticalClearance,
    unknown,
    modeled,
    interpolated
};
struct Source {
    std::string source, member, fingerprint, cell, edition, update, producer, crs, datum, units;
    unsigned scale{};
};
struct FeatureId {
    std::string source, member, fingerprint, sourceId, type;
    std::optional<std::size_t> ordinal;
    std::shared_ptr<const detail::Pin> lease;
};
struct FeatureSummary {
    FeatureId id;
    std::string cell, objectClass, name;
    std::optional<GeoBounds> bounds;
};
struct Attribute {
    std::string name, value;
};
struct Association {
    std::string layer, id, association, role;
};
struct LocalDatumOrigin {
    std::string source, member, fingerprint;
    int method{};
    std::optional<std::size_t> ordinal;
    std::optional<int> kind;
    std::string sourceType, sourceId;
    bool operator==(const LocalDatumOrigin&) const = default;
};
struct DepthEvidence {
    DepthKind kind{DepthKind::unknown};
    std::optional<double> value, upperValue;
    std::optional<GeoPosition> position;
    std::string datum, units, attribute;
    bool uncertain{true};
    std::optional<double> verticalAccuracyMeters, horizontalAccuracyMeters;
    std::optional<LocalDatumOrigin> localOrigin;
};
struct Feature {
    FeatureId id;
    Source chart;
    // The description has the attributes in words, one line each.
    std::string objectClass, description;
    std::string name;  // In the language of the portrayal, otherwise in English.
    std::string light; // As on a chart, for example Fl(2)R 5s 15m 10M.
    std::vector<Attribute> attributes, sourceAttributes, supportingText;
    std::vector<Association> associations;
    std::vector<std::uint8_t> geometryWkb;
    std::vector<DepthEvidence> depths;
    std::optional<double> distanceMeters;
    bool modeled{}, barrier{}, restricted{}, overhead{};
    // An attribute, a charted value or a linked record could not be resolved.
    bool incomplete{};
};
struct SearchRequest {
    std::string text, objectClass;
    std::optional<GeoBounds> bounds;
    std::size_t limit{50};
};
// An S-101 or source class. With values, an object counts only if this
// attribute lists one of them.
struct ObjectKind {
    std::string objectClass, attribute{};
    std::vector<std::string> values{};
};
// The same class and attribute filters used by the viewer. Combine or customize
// the returned kinds before submitting a search.
enum class ObjectCategory {
    marinas, anchorages, moorings, fuel, services, slipways,
    locks, bridges, lights, buoys, hazards, rescue
};
[[nodiscard]] std::vector<ObjectKind> objectKinds(ObjectCategory);

// A search for a person: the words of a name in any order and possibly not yet
// complete, any of these classes, or both.
struct ObjectRequest {
    std::string name;
    std::vector<ObjectKind> kinds;
    GeoPosition near;
    std::optional<double> radiusMeters;
    std::size_t limit{50};
};
struct FoundObject {
    FeatureSummary feature;
    std::string otherName; // In another language, where that one matched.
    std::string light; // As on a chart, for example Fl(2)R 5s 15m 10M.
    // The lowest clearance and the depth. Empty if not charted, or in an unknown unit.
    std::optional<double> clearanceMeters, depthMeters;
    std::vector<Attribute> attributes;
    GeoPosition position; // On the object, close to its middle.
    double distanceMeters{};
    std::optional<double> bearingTrue; // Empty inside an area.
    unsigned scale{};
};
struct FoundObjects {
    std::vector<FoundObject> objects;
    bool more{};       // There are others beyond the limit.
    bool incomplete{}; // Some installed charts could not be read.
};
struct Observations {
    std::vector<Feature> features;
    std::vector<Source> coverageSources;
    std::vector<GeoPosition> gaps;
    Coverage coverage{Coverage::unknown};
    bool complete{};
    std::shared_ptr<const detail::EvidenceRevision> revision;
};
struct Land {
    GeoPosition position;
    double distanceMeters;
    std::optional<double> bearingTrue;
    bool inside;
    Source source;
};
struct FeaturePicked {
    FeatureId id;
};
// Where a picked object is on the screen.
struct PickedPoint {
    bool symbol{};        // Otherwise a line or an area, and the picked point itself.
    GeoPosition position; // What the symbol marks.
    double distancePixels{};
    std::optional<double> sounding; // The number that was hit, in the units of its chart.
};
struct PickResult {
    std::optional<GeoPosition> position;
    std::vector<FeatureId> features;
    bool truncated{}, raster{};
    std::vector<PickedPoint> points; // One for each feature, in the same order.
};
enum class Product { tide, current };
struct Station {
    std::string id, name;
    GeoPosition position;
    Product product{};
    int bin{};
    std::optional<double> depthMeters;
    bool subordinate{};
    double distanceMeters{}, bearingTrue{};
    std::string reference, provider;
};
struct Sample {
    UtcTime timestamp;
    double value, north;
};
struct Prediction {
    Station station;
    std::vector<Sample> samples;
    std::optional<Sample> atTime, nextHigh, nextLow;
    std::optional<double> speedMetersPerSecond, directionTrue;
    bool harmonic{}, observation{};
};
struct ContextInfo {
    std::optional<GeoPosition> position, lastKnown;
    std::optional<double> distanceMeters, bearingTrue, scale;
    std::optional<Land> nearestLand;
    std::optional<Prediction> water;
    std::optional<double> currentMetersPerSecond, currentTrue;
    std::vector<Feature> depths;
    Coverage coverage{Coverage::unknown};
    UtcTime sampled{};
    bool stale{}, unavailable{}, incomplete{};
};
struct QueryCompleted {
    Operation operation;
};
struct QueryFailed {
    Operation operation;
};
template <class T> struct QueryTask {
    Operation operation;
    Result<std::shared_ptr<const T>> result() const {
        auto state = operation.result();
        if (!state)
            return state.error();
        if (!*data)
            return Error{ErrorCode::unavailable, "No query data"};
        return *data;
    }

private:
    friend class Queries;
    QueryTask(Operation op, std::shared_ptr<std::shared_ptr<const T>> value)
        : operation(std::move(op)), data(std::move(value)) {}
    std::shared_ptr<std::shared_ptr<const T>> data;
};
class Queries {
public:
    Result<PickResult> pick(Pixel, double tolerance = 4);
    Result<Feature> feature(const FeatureId&, std::stop_token = {}) const;
    Result<std::vector<FeatureSummary>> search(const SearchRequest&) const;
    // Looks through the local database and every installed pack. The best match
    // of the name comes first, then the nearest object. An object that several
    // charts show is listed once.
    Result<FoundObjects> findObjects(const ObjectRequest&, std::stop_token = {}) const;
    Result<QueryTask<FoundObjects>> findObjectsAsync(ObjectRequest);
    Result<Observations> depthAt(GeoPosition, double radiusMeters = 0, std::stop_token = {}) const;
    Result<Observations> coverageAt(GeoPosition, std::stop_token = {}) const;
    Result<Land> nearestLand(GeoPosition, std::stop_token = {}) const;
    Result<Observations> featuresWithin(GeoBounds, std::stop_token = {}) const;
    Result<Observations> routingEvidence(GeoBounds, std::stop_token = {}) const;
    Result<Observations> routingEvidence(std::span<const GeoPosition>, double radiusMeters, std::stop_token = {},
                                         RoutingDataPolicy = RoutingDataPolicy::allAvailable,
                                         std::span<const double> segmentRadii = {}) const;
    Result<Observations> featuresAlongRoute(std::span<const GeoPosition>, double corridorMeters = 0,
                                            std::stop_token = {}) const;
    Result<Observations> depthEvidenceAlongRoute(std::span<const GeoPosition>, double corridorMeters = 0,
                                                 std::stop_token = {}) const;
    Result<Observations> chartCoverageAlongRoute(std::span<const GeoPosition>, double radiusMeters, std::stop_token = {}) const;
    Result<Observations> chartCoverageAlongRoute(std::span<const GeoPosition>, std::stop_token = {}) const;
    Result<Station> nearestTideStation(GeoPosition) const;
    Result<Station> nearestCurrentStation(GeoPosition) const;
    Result<Prediction> tideAt(GeoPosition, UtcTime, std::stop_token = {}) const;
    Result<Prediction> currentAt(GeoPosition, UtcTime, std::stop_token = {}) const;
    Result<Sample> nextHighWater(GeoPosition, UtcTime, std::stop_token = {}) const;
    Result<Sample> nextLowWater(GeoPosition, UtcTime, std::stop_token = {}) const;
    template <class T, class Fn> Result<QueryTask<T>> async(Fn fn) {
        auto data = std::make_shared<std::shared_ptr<const T>>();
        auto op = submit([this, fn = std::move(fn), data](std::stop_token stop, auto) mutable -> Result<void> {
            auto r = fn(std::as_const(*this), stop);
            if (!r)
                return r.error();
            *data = std::make_shared<const T>(std::move(r).value());
            return {};
        });
        if (!op)
            return op.error();
        return QueryTask<T>{op.value(), std::move(data)};
    }
    void enableContexts(bool enabled = true);

private:
    friend struct detail::Scene;
    friend class Navigation;
    friend class Routing;
    bool current(const std::shared_ptr<const detail::EvidenceRevision>&) const;
    explicit Queries(detail::Scene&);
    detail::Scene& scene;
    Result<Operation> submit(Work);
    void sample();
    ContextInfo read(Context) const;
};
} // namespace chart_api::chart
