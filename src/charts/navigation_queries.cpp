/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "charts/navigation_queries.hpp"
#include "charts/spatial_partition.hpp"
#include "charts/pack_context.hpp"
#include "scheduler/parallel.hpp"
#include "enc/chart_observations.hpp"
#include "util/xxhash64.hpp"

#include <geos_c.h>
#include <ogr_geometry.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <limits>
#include <map>
#include <mutex>
#include <numbers>
#include <numeric>
#include <ranges>
#include <set>
#include <stdexcept>
#include <thread>
#include <tuple>
#include <unordered_map>

namespace chart {
namespace {

constexpr double radians = std::numbers::pi / 180.0;
constexpr double earthRadius = 6'371'008.8;
constexpr double corridorSectionMetres = 50'000;
constexpr std::size_t maximumSections = 1'024;
constexpr std::size_t maximumCoverageSources = 256;
constexpr std::size_t maximumVertices = 16'384;
constexpr std::size_t maximumProjectedVertices = 262'144;

using Shape = std::unique_ptr<OGRGeometry>;

struct DestroyShape {
    GEOSContextHandle_t context;
    void operator()(GEOSGeometry* geometry) const { GEOSGeom_destroy_r(context, geometry); }
};
using GeosShape = std::unique_ptr<GEOSGeometry, DestroyShape>;

class Geos {
public:
    Geos() : context_(GEOS_init_r()) {
        if (!context_) throw std::runtime_error("Cannot initialize GEOS");
    }
    ~Geos() { GEOS_finish_r(context_); }
    Geos(const Geos&) = delete;
    Geos& operator=(const Geos&) = delete;

    operator GEOSContextHandle_t() const { return context_; }
    GeosShape own(GEOSGeometry* result) const { return GeosShape(result, {context_}); }
    GeosShape read(const OGRGeometry& geometry) const { return own(geometry.exportToGEOS(context_)); }

private:
    GEOSContextHandle_t context_;
};

bool longitudeValid(GeoPoint point) {
    return std::abs(point.longitude) <= 180 && std::abs(point.latitude) <= 90;
}

void validate(const NavigationQuery& query) {
    const auto verticesValid = [](const auto& points) {
        return points.size() <= maximumVertices && std::ranges::all_of(points, longitudeValid);
    };
    if (!verticesValid(query.points)) throw std::invalid_argument("Invalid WGS84 query vertices");
    std::size_t vertices = query.points.size();
    for (const auto& hole : query.holes) {
        if (!verticesValid(hole) || hole.size() < 3 || hole.size() > maximumVertices - vertices) {
            throw std::invalid_argument("Invalid WGS84 query polygon holes");
        }
        vertices += hole.size();
    }
    if (query.kind != NavigationQueryKind::polygon && !query.holes.empty()) {
        throw std::invalid_argument("Holes require a polygon query");
    }
    switch (query.kind) {
    case NavigationQueryKind::point:
    case NavigationQueryKind::nearest:
        if (query.points.size() != 1) throw std::invalid_argument("A point query needs one WGS84 position");
        break;
    case NavigationQueryKind::polyline:
    case NavigationQueryKind::corridor:
        if (query.points.size() < 2) throw std::invalid_argument("A line query needs at least two WGS84 positions");
        break;
    case NavigationQueryKind::polygon:
        if (query.points.size() < 3) throw std::invalid_argument("A polygon query needs at least three vertices");
        break;
    }
    if ((query.kind == NavigationQueryKind::nearest || query.kind == NavigationQueryKind::corridor) &&
        !(query.radiusMetres > 0 && query.radiusMetres <= 100'000)) {
        throw std::invalid_argument("Search distance must be positive and at most 100,000 metres");
    }
    if (query.limit == 0 || query.limit > 1'000 || query.candidateLimit == 0 || query.candidateLimit > 1'000'000) {
        throw std::invalid_argument("Navigation query limits are out of range");
    }
    if (query.shallowDepthMetres && !std::isfinite(*query.shallowDepthMetres)) {
        throw std::invalid_argument("Invalid shallow depth threshold");
    }
    if (query.kind == NavigationQueryKind::nearest && query.cursor) {
        throw std::invalid_argument("Nearest queries return a bounded set ordered by distance");
    }
}

std::uint64_t navigationScope(const NavigationQuery& query) {
    Xxh64 hash;
    const auto add = [&](const auto& value) { hash.add(&value, sizeof(value)); };
    const auto addScalar = [&](double value) { add(value == 0 ? 0.0 : value); };
    const auto addPoints = [&](std::span<const GeoPoint> points) {
        add(points.size());
        for (const auto point : points) {
            addScalar(point.longitude);
            addScalar(point.latitude);
        }
    };
    add(query.kind);
    add(query.subset);
    addPoints(query.points);
    add(query.holes.size());
    for (const auto& hole : query.holes) addPoints(hole);
    if (query.kind == NavigationQueryKind::nearest || query.kind == NavigationQueryKind::corridor) {
        addScalar(query.radiusMetres);
        for (double radius : query.segmentRadii) addScalar(radius);
    }
    add(query.shallowDepthMetres.has_value());
    if (query.shallowDepthMetres) addScalar(*query.shallowDepthMetres);
    if (!query.featureClass.empty()) hash.add(query.featureClass.data(), query.featureClass.size());
    return hash.value();
}

double alignedLongitude(double longitude, double reference) {
    // Avoid rounding the same vertex differently at the two ends of a ring.
    // A nonzero gap, even below survey precision, invalidates GEOS polygons.
    if (std::abs(longitude-reference) <= 180.) return longitude;
    return longitude + 360.*std::nearbyint((reference-longitude)/360.);
}

double canonicalLongitude(double longitude) {
    return std::remainder(longitude, 360.0);
}

FeatureQueryExtent wrappedExtent(FeatureQueryExtent extent) {
    if (extent.east - extent.west >= 360) return {-180, extent.south, 180, extent.north};
    const auto west = canonicalLongitude(extent.west);
    const auto east = canonicalLongitude(extent.east);
    // Intervals including the seam also include the opposite representation.
    return {west == -180 ? 180 : west, extent.south, east == 180 ? -180 : east, extent.north};
}

FeatureQueryExtent metricExtent(GeoPoint centre, double distance) {
    // Conservative spherical envelope for an ellipsoidal distance.
    const auto angle = distance * 1.01 / earthRadius;
    const auto south = std::max(-90.0, centre.latitude - angle / radians);
    const auto north = std::min(90.0, centre.latitude + angle / radians);
    if (south == -90 || north == 90) return {centre.longitude - 180, south, centre.longitude + 180, north};
    const auto delta = std::asin(std::sin(angle) / std::cos(centre.latitude * radians)) / radians;
    return {centre.longitude - delta, south, centre.longitude + delta, north};
}

// Boxes along a corridor section. Together they enclose its metric predicate.
void addWindows(std::vector<FeatureQueryExtent>& windows, GeoPoint first, double bearing, double length, double radius) {
    const auto count = std::max(1, static_cast<int>(std::ceil(length / std::max(2'000., 2 * radius))));
    for (int i = 0; i < count; ++i)
        windows.push_back(wrappedExtent(metricExtent(geodesicDirect(first, bearing, (i + 0.5) * length / count),
                                                     length / count / 2 + radius)));
}

bool overlaps(FeatureQueryExtent a, FeatureQueryExtent b) {
    if (b.north < a.south || b.south > a.north) return false;
    if (b.east - b.west > 180 || a.east - a.west > 180) return true;
    const auto shift = 360.0 * std::round((std::midpoint(a.west, a.east) - std::midpoint(b.west, b.east)) / 360.0);
    return a.west <= b.east + shift && a.east >= b.west + shift;
}

class SourceProjectionLimit : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

struct MetricEdgeWorkspace {
    const ResourceManager* resources;
    std::stop_token stop;
    double tolerance;
    ResourceReservation reservation{};
    std::size_t sourceVertices{};
    std::size_t added{};

    void countSourceVertices(std::size_t count) {
        if (count > maximumProjectedVertices - sourceVertices - added) {
            throw SourceProjectionLimit("Chart edges exceed the metric vertex limit");
        }
        sourceVertices += count;
    }

    void addVertex() {
        if (sourceVertices + added == maximumProjectedVertices) {
            throw SourceProjectionLimit("Chart edges exceed the metric vertex limit");
        }
        constexpr std::size_t chunk = 32;
        // The projected curve, GDAL and GEOS can hold the new coordinate
        // simultaneously. Include vector growth and topology workspace.
        constexpr auto bytes = chunk * 128;
        if (resources && added % chunk == 0) {
            if (added == 0) {
                auto reserved = resources->tryReserve(ResourceKind::query, bytes, Priority::visibleChart);
                if (!reserved) throw ResourcePressure("Cannot reserve metric chart edge vertices");
                reservation = std::move(*reserved);
            } else if (!reservation.tryGrow(bytes, Priority::visibleChart)) {
                throw ResourcePressure("Cannot reserve metric chart edge vertices");
            }
        }
        ++added;
    }
};

// The local metric projection of a small region as a polynomial. A geodesic for
// every vertex of a detailed chart takes much longer than the test it serves.
class LocalProjection {
public:
    // Use it only where it stays within a micrometre of `exact`.
    static std::shared_ptr<const LocalProjection> fit(GeoPoint centre, FeatureQueryExtent box, const auto& exact) {
        auto result = std::make_shared<LocalProjection>();
        result->centre_ = {std::midpoint(box.west, box.east), std::midpoint(box.south, box.north)};
        result->halfWidth_ = (box.east - box.west) / 2;
        result->halfHeight_ = (box.north - box.south) / 2;
        if (!(result->halfWidth_ > 0 && result->halfWidth_ < 2 && result->halfHeight_ > 0 && result->halfHeight_ < 1) ||
            std::abs(centre.latitude) > 75) return {};
        // Interpolate in both directions at Chebyshev nodes.
        std::array<double, terms> nodes{};
        for (int i = 0; i < terms; ++i) nodes[i] = std::cos(std::numbers::pi * (i + 0.5) / terms);
        for (int row = 0; row < terms; ++row)
            for (int column = 0; column < terms; ++column) {
                const auto value = exact(GeoPoint{result->centre_.longitude + nodes[column] * result->halfWidth_,
                                                  result->centre_.latitude + nodes[row] * result->halfHeight_});
                for (int n = 0; n < terms; ++n)
                    for (int m = 0; m < terms; ++m) {
                        const double weight = (n ? 2. : 1.) * (m ? 2. : 1.) / (terms * terms) *
                            std::cos(std::numbers::pi * n * (row + 0.5) / terms) *
                            std::cos(std::numbers::pi * m * (column + 0.5) / terms);
                        result->x_[n][m] += weight * value.x;
                        result->y_[n][m] += weight * value.y;
                    }
            }
        for (const double v : {-1., -0.55, 0.05, 0.6, 1.})
            for (const double u : {-1., -0.45, 0.1, 0.5, 1.}) {
                const GeoPoint at{result->centre_.longitude + u * result->halfWidth_,
                                  result->centre_.latitude + v * result->halfHeight_};
                const auto expected = exact(at);
                const auto actual = result->forward(at);
                if (!actual || !(std::hypot(actual->x - expected.x, actual->y - expected.y) < 1e-6)) return {};
            }
        return result;
    }
    std::optional<Point> forward(GeoPoint point) const {
        const double u = (point.longitude - centre_.longitude) / halfWidth_;
        const double v = (point.latitude - centre_.latitude) / halfHeight_;
        if (!(std::abs(u) <= 1 + 1e-9 && std::abs(v) <= 1 + 1e-9)) return {};
        std::array<double, terms> across{1, u}, along{1, v};
        for (int i = 2; i < terms; ++i) {
            across[i] = 2 * u * across[i - 1] - across[i - 2];
            along[i] = 2 * v * along[i - 1] - along[i - 2];
        }
        Point result{};
        for (int n = 0; n < terms; ++n) {
            double x = 0, y = 0;
            for (int m = 0; m < terms; ++m) {
                x += x_[n][m] * across[m];
                y += y_[n][m] * across[m];
            }
            result.x += along[n] * x;
            result.y += along[n] * y;
        }
        return result;
    }

private:
    static constexpr int terms = 6;
    GeoPoint centre_{};
    double halfWidth_{}, halfHeight_{};
    std::array<std::array<double, terms>, terms> x_{}, y_{};
};

class Projection {
public:
    Projection(GeoPoint centre, bool metric) : centre_(centre), metric_(metric) {}

    // Speed up the projection of positions within a box around the centre.
    void prepare(FeatureQueryExtent box) {
        if (metric_) local_ = LocalProjection::fit(centre_, box, [&](GeoPoint point) { return forward(point); });
    }

    Point forward(GeoPoint point) const {
        if (!metric_) return {point.longitude, point.latitude};
        if (local_)
            if (const auto near = local_->forward(point)) return *near;
        const auto geodesic = geodesicInverse(centre_, point);
        const auto bearing = geodesic.initialBearingDegrees * radians;
        return {geodesic.distanceMetres * std::sin(bearing), geodesic.distanceMetres * std::cos(bearing)};
    }

    GeoPoint inverse(Point point) const {
        if (!metric_) return {canonicalLongitude(point.x), point.y};
        return geodesicDirect(centre_, std::atan2(point.x, point.y) / radians, std::hypot(point.x, point.y));
    }

    bool metric() const { return metric_; }
    Projection shifted(double longitude) const {
        return {{centre_.longitude + longitude, centre_.latitude}, metric_};
    }

    bool line(OGRSimpleCurve& line, double reference, MetricEdgeWorkspace* edges) const {
        if (edges && line.getNumPoints() > 1) return metricLine(line, reference, *edges);
        double previous = reference;
        for (int i = 0; i < line.getNumPoints(); ++i) {
            const auto longitude = alignedLongitude(line.getX(i), previous);
            previous = longitude;
            const auto projected = forward({longitude, line.getY(i)});
            line.setPoint(i, projected.x, projected.y);
        }
        return true;
    }

    bool map(OGRGeometry& geometry, MetricEdgeWorkspace* edges = nullptr) const {
        switch (wkbFlatten(geometry.getGeometryType())) {
        case wkbPoint: {
            if (geometry.IsEmpty()) return true;
            auto* point = geometry.toPoint();
            const auto projected = forward({alignedLongitude(point->getX(), centre_.longitude), point->getY()});
            point->setX(projected.x);
            point->setY(projected.y);
            return true;
        }
        case wkbLineString:
            return line(*geometry.toLineString(), centre_.longitude, edges);
        case wkbPolygon: {
            auto& polygon = *geometry.toPolygon();
            auto* exterior = polygon.getExteriorRing();
            if (!exterior || exterior->IsEmpty()) return true;
            auto reference = alignedLongitude(exterior->getX(0), centre_.longitude);
            double west = reference, east = reference;
            for (int i = 1; i < exterior->getNumPoints(); ++i) {
                reference = alignedLongitude(exterior->getX(i), reference);
                west = std::min(west, reference);
                east = std::max(east, reference);
            }
            if (!line(*exterior, centre_.longitude, edges)) return false;
            for (int i = 0; i < polygon.getNumInteriorRings(); ++i) {
                if (!line(*polygon.getInteriorRing(i), std::midpoint(west, east), edges)) return false;
            }
            return true;
        }
        case wkbMultiPoint:
        case wkbMultiLineString:
        case wkbMultiPolygon:
        case wkbGeometryCollection:
            return std::ranges::all_of(*geometry.toGeometryCollection(), [&](auto* part) { return map(*part, edges); });
        default:
            return false;
        }
    }

private:
    Point metricVertex(GeoPoint source) const {
        const auto point = forward(source);
        // Near the antipode the projection can flip across the entire map.
        // Such a source geometry cannot safely participate in this predicate.
        if (!(std::hypot(point.x, point.y) < 19'000'000)) {
            throw SourceProjectionLimit("Chart edge approaches the local projection singularity");
        }
        return point;
    }

    bool metricLine(OGRSimpleCurve& line, double reference, MetricEdgeWorkspace& edges) const {
        const auto count = static_cast<std::size_t>(line.getNumPoints());
        edges.countSourceVertices(count);
        std::vector<Point> points;
        points.reserve(count);
        GeoPoint previous{alignedLongitude(line.getX(0), reference), line.getY(0)};
        auto projectedPrevious = metricVertex(previous);
        points.push_back(projectedPrevious);
        const auto edge = [&](const auto& split, GeoPoint first, Point a, GeoPoint last, Point b,
                              unsigned depth) -> bool {
            if (edges.stop.stop_requested()) return false;
            const GeoPoint middle{std::midpoint(first.longitude, last.longitude),
                                  std::midpoint(first.latitude, last.latitude)};
            const auto midpoint = metricVertex(middle);
            const auto error = std::hypot(midpoint.x - std::midpoint(a.x, b.x), midpoint.y - std::midpoint(a.y, b.y));
            const auto span = std::max(std::abs(last.longitude - first.longitude),
                                       std::abs(last.latitude - first.latitude));
            // Preserve the source longitude/latitude segment. Limiting the
            // angular step also prevents accepting large intervals solely
            // because their projected midpoint happens to lie on the chord.
            if (span <= 0.25 && error <= edges.tolerance) {
                points.push_back(b);
                return true;
            }
            if (depth == 24) throw SourceProjectionLimit("Chart edge exceeds the metric refinement limit");
            edges.addVertex();
            return split(split, first, a, middle, midpoint, depth + 1) &&
                   split(split, middle, midpoint, last, b, depth + 1);
        };
        for (int i = 1; i < line.getNumPoints(); ++i) {
            const GeoPoint next{alignedLongitude(line.getX(i), previous.longitude), line.getY(i)};
            const auto projectedNext = metricVertex(next);
            if (!edge(edge, previous, projectedPrevious, next, projectedNext, 0)) return false;
            previous = next;
            projectedPrevious = projectedNext;
        }
        line.setNumPoints(static_cast<int>(points.size()));
        for (std::size_t i = 0; i < points.size(); ++i) {
            line.setPoint(static_cast<int>(i), points[i].x, points[i].y);
        }
        return true;
    }

    GeoPoint centre_;
    bool metric_;
    std::shared_ptr<const LocalProjection> local_;
};

// A box around a section, turned to its direction. The map is affine in
// degrees, so it keeps straight edges straight.
struct TurnedBox {
    GeoPoint centre;
    double cosine{1}, sine{}, scale{1};
    double left{}, bottom{}, right{}, top{};

    Point turn(double x, double y) const {
        x = (x - centre.longitude) * scale;
        y -= centre.latitude;
        return {x * cosine + y * sine, y * cosine - x * sine};
    }
    Point restore(double u, double v) const {
        return {centre.longitude + (u * cosine - v * sine) / scale, centre.latitude + u * sine + v * cosine};
    }
};

// Call fn for every line and ring of a geometry.
void visitCurves(OGRGeometry& shape, const auto& fn) {
    switch (wkbFlatten(shape.getGeometryType())) {
    case wkbLineString: fn(*shape.toLineString()); break;
    case wkbPolygon:
        for (auto* ring : *shape.toPolygon()) fn(*ring);
        break;
    case wkbMultiLineString:
    case wkbMultiPolygon:
        for (auto* part : *shape.toGeometryCollection()) visitCurves(*part, fn);
        break;
    default: break;
    }
}

struct CoverageGeometry {
    GeosShape positive;
    GeosShape negative;
};

struct DestroyPrepared {
    GEOSContextHandle_t context;
    void operator()(const GEOSPreparedGeometry* geometry) const { GEOSPreparedGeom_destroy_r(context, geometry); }
};

struct QueryPart {
    Projection projection;
    FeatureQueryExtent extent;
    GeosShape predicate;
    std::map<std::size_t, CoverageGeometry> coverage;
    std::optional<double> nearestRadius{};
    double edgeTolerance{};
    // The axis of a metric section and the reserve around it.
    std::array<Point, 2> axis{};
    double radius{};
    // Encloses the metric predicate in source coordinates, with a margin. It
    // rejects and trims a geometry before the expensive projection.
    GeosShape strip{};
    std::unique_ptr<const GEOSPreparedGeometry, DestroyPrepared> preparedStrip{};
    TurnedBox box{};
    // Smaller boxes for the index scan of a long section.
    std::vector<FeatureQueryExtent> windows{};
    // Identifies the section with its projection. Zero if it has no strip.
    std::uint64_t key{};
};

Shape parseShape(std::span<const std::uint8_t> geometry) {
    if (geometry.empty()) return {};
    OGRGeometry* parsed{};
    if (OGRGeometryFactory::createFromWkb(geometry.data(), nullptr, &parsed, geometry.size(), wkbVariantIso) != OGRERR_NONE) {
        return {};
    }
    Shape result(parsed);
    if (result->hasCurveGeometry()) result.reset(result->getLinearGeometry());
    if (result && result->IsEmpty()) return {};
    return result;
}

GeosShape projected(const Geos& geos, const QueryPart& part, const OGRGeometry& shape,
                    MetricEdgeWorkspace* edges = nullptr) {
    Shape copy(shape.clone());
    copy->flattenTo2D();
    if (!part.projection.map(*copy, edges)) return geos.own(nullptr);
    return geos.read(*copy);
}

struct ProjectedCopies {
    ResourceReservation reservation;
    std::vector<GeosShape> geometry;
    bool incomplete{};
    // Set if the copies have passed the check already.
    bool checked{};

    bool valid(const Geos& geos, const GeosShape& shape) const {
        return shape && (checked || GEOSisValid_r(geos, shape.get()) == 1);
    }
};

// The survey of a passage, its metadata, the comparison of scales and the
// coverage check all look at the same chart geometry. A depth area can hold
// thousands of islands and takes milliseconds to check and project. Remember
// the outcome by a hash of the content.
class KnownShapes {
public:
    struct Summary {
        FeatureQueryExtent extent;
        int dimension{};
        bool valid{};
    };

    std::optional<Summary> summary(std::uint64_t shape) const {
        const std::lock_guard lock(mutex_);
        const auto it = summaries_.find(shape);
        return it == summaries_.end() ? std::nullopt : std::optional{it->second};
    }
    void remember(std::uint64_t shape, const Summary& summary) {
        const std::lock_guard lock(mutex_);
        if (summaries_.size() >= maximumSummaries) summaries_.clear();
        summaries_.insert_or_assign(shape, summary);
    }

    // A valid projected copy, or null.
    GeosShape projected(const Geos& geos, std::uint64_t shape, std::uint64_t section) const {
        const std::lock_guard lock(mutex_);
        const auto it = copies_.find(key(shape, section));
        return geos.own(it == copies_.end() ? nullptr : GEOSGeom_clone_r(geos, it->second.get()));
    }
    void remember(std::uint64_t shape, std::uint64_t section, const GEOSGeometry* copy) {
        const auto size = 512 + 24 * static_cast<std::size_t>(std::max(0, GEOSGetNumCoordinates_r(geos_, copy)));
        if (size > maximumBytes / 16) return;
        const std::lock_guard lock(mutex_);
        if (bytes_ + size > maximumBytes) copies_.clear(), bytes_ = 0;
        auto own = geos_.own(GEOSGeom_clone_r(geos_, copy));
        if (own && copies_.try_emplace(key(shape, section), std::move(own)).second) bytes_ += size;
    }

    static KnownShapes& shared() {
        static KnownShapes shapes;
        return shapes;
    }

private:
    static constexpr std::size_t maximumSummaries = 32'768, maximumBytes = 6 << 20;
    static std::uint64_t key(std::uint64_t shape, std::uint64_t section) {
        Xxh64 hash;
        hash.add(&shape, sizeof(shape));
        hash.add(&section, sizeof(section));
        return hash.value();
    }

    const Geos geos_;
    mutable std::mutex mutex_;
    std::unordered_map<std::uint64_t, Summary> summaries_;
    std::unordered_map<std::uint64_t, GeosShape> copies_;
    std::size_t bytes_{};
};

ProjectedCopies projectedCopies(const Geos& geos, const QueryPart& part, const OGRGeometry& shape,
                                const ResourceManager* resources, std::stop_token stop) {
    ProjectedCopies result;
    auto& copies = result.geometry;
    if (part.projection.metric()) {
        MetricEdgeWorkspace edges{resources, stop, part.edgeTolerance};
        copies.push_back(projected(geos, part, shape, &edges));
        result.reservation = std::move(edges.reservation);
        return result;
    }
    Shape unwrapped(shape.clone());
    unwrapped->flattenTo2D();
    OGREnvelope bounds;
    if (part.projection.map(*unwrapped)) unwrapped->getEnvelope(&bounds);
    if (!bounds.IsInit() || !std::isfinite(bounds.MinX) || !std::isfinite(bounds.MaxX) ||
        bounds.MaxX - bounds.MinX > 360.0) {
        copies.push_back(geos.own(nullptr));
        return result;
    }
    // The first vertex determines a continuous representation, not which
    // world copy intersects the query. Test each translated extent that fits.
    const auto first = std::ceil((part.extent.west - bounds.MaxX) / 360.0);
    const auto last = std::floor((part.extent.east - bounds.MinX) / 360.0);
    for (auto world = first; world <= last; ++world) {
        if (world == 0) {
            copies.push_back(geos.read(*unwrapped));
            continue;
        }
        Shape translated(shape.clone());
        translated->flattenTo2D();
        const auto projection = part.projection.shifted(world * 360.0);
        copies.push_back(projection.map(*translated) ? geos.read(*translated) : geos.own(nullptr));
    }
    return result;
}

// A chart geometry in its source coordinates.
struct LocatedShape {
    FeatureQueryExtent extent{};
    std::uint64_t key{};

    // The WKB has to outlive this object.
    LocatedShape(const Geos& geos, std::span<const std::uint8_t> wkb) : source(wkb), geographic(geos.own(nullptr)) {
        const auto size = wkb.size();
        Xxh64 hash;
        hash.add(&size, sizeof(size));
        hash.add(wkb.data(), size);
        key = hash.value();
        if ((known = KnownShapes::shared().summary(key))) {
            extent = known->extent;
            return;
        }
        if (!geometry()) return;
        OGREnvelope bounds;
        shape->getEnvelope(&bounds);
        extent = {bounds.MinX, bounds.MinY, bounds.MaxX, bounds.MaxY};
        known = {extent, shape->getDimension(), false};
        KnownShapes::shared().remember(key, *known);
    }

    explicit operator bool() const { return known.has_value(); }
    int dimension() const { return known ? known->dimension : -1; }
    const OGRGeometry* geometry() {
        if (!shape) shape = parseShape(source);
        return shape.get();
    }

    // The part around a section, in source coordinates. Empty geometry if
    // there is none. Null if the whole geometry has to be projected instead.
    Shape around(const Geos& geos, const QueryPart& part) {
        // The longitudes of a geometry across the date line are not in order.
        if (!part.preparedStrip || !(extent.west > -180 && extent.east < 180 && extent.east - extent.west <= 180)) return {};
        if (!geometry()) return {};
        const auto where = place(part.box);
        if (where == Place::irregular) return {};
        if (where == Place::outside) return std::make_unique<OGRGeometryCollection>();
        if (where == Place::inside && known->valid) return outline(part.box);
        if (!read) {
            read = true;
            Shape flat(shape->clone());
            flat->flattenTo2D();
            geographic = geos.read(*flat);
        }
        if (!geographic) return {};
        const auto touches = GEOSPreparedIntersects_r(geos, part.preparedStrip.get(), geographic.get());
        if (touches == 0) return std::make_unique<OGRGeometryCollection>();
        if (touches != 1) return {};
        // Trimming a small geometry costs more than it saves. An invalid one
        // has to reach the checks of the caller.
        if (dimension() == 0) return select(part.box);
        if (where != Place::inside && GEOSGetNumCoordinates_r(geos, geographic.get()) <= 64) return {};
        if (!known->valid) {
            if (GEOSisValid_r(geos, geographic.get()) != 1) return {};
            known->valid = true;
            KnownShapes::shared().remember(key, *known);
        }
        if (where == Place::inside) return outline(part.box);
        if (auto local = clip(geos, part.box)) return local;
        const auto trimmed = geos.own(GEOSIntersection_r(geos, geographic.get(), part.strip.get()));
        if (!trimmed || GEOSGeomTypeId_r(geos, trimmed.get()) == GEOS_GEOMETRYCOLLECTION) return {};
        return Shape(OGRGeometryFactory::createFromGEOS(geos, trimmed.get()));
    }

private:
    enum class Place { outside, inside, crossing, irregular };

    // One pass over the vertices finds the many shapes with no edge near a
    // section. The rest need their topology. An irregular area covers the
    // section twice, or has a hole there and nothing around it.
    Place place(const TurnedBox& box) const {
        bool crossing = false, irregular = false, known = true;
        int covered = 0;
        const double x = std::midpoint(box.left, box.right), y = std::midpoint(box.bottom, box.top);
        const auto side = [&](Point at) {
            return (at.x < box.left ? 1 : 0) | (at.x > box.right ? 2 : 0) | (at.y < box.bottom ? 4 : 0) | (at.y > box.top ? 8 : 0);
        };
        // How many times the line runs around the section.
        const auto turns = [&](const OGRSimpleCurve& line) {
            const int count = line.getNumPoints();
            int result = 0;
            if (count < 2) crossing |= count == 1;
            if (crossing || count < 2) return 0;
            auto from = box.turn(line.getX(0), line.getY(0));
            auto before = side(from);
            for (int i = 1; i < count; ++i) {
                const auto to = box.turn(line.getX(i), line.getY(i));
                const auto after = side(to);
                if (!(before & after)) {
                    crossing = true;
                    return 0;
                }
                if ((from.y > y) != (to.y > y) && x < from.x + (y - from.y) / (to.y - from.y) * (to.x - from.x))
                    result += to.y > from.y ? 1 : -1;
                from = to, before = after;
            }
            return std::abs(result);
        };
        const auto area = [&](const OGRPolygon& polygon) {
            int around = 0, holes = 0;
            for (const auto* ring : polygon) {
                irregular |= ring->getNumPoints() < 4 || !ring->get_IsClosed();
                (ring == polygon.getExteriorRing() ? around : holes) += turns(*ring);
            }
            irregular |= around > 1 || holes > around;
            covered += around - holes;
        };
        switch (wkbFlatten(shape->getGeometryType())) {
        case wkbLineString: turns(*shape->toLineString()); break;
        case wkbMultiLineString:
            for (const auto* line : *shape->toMultiLineString()) turns(*line);
            break;
        case wkbPolygon: area(*shape->toPolygon()); break;
        case wkbMultiPolygon:
            for (const auto* polygon : *shape->toMultiPolygon()) area(*polygon);
            break;
        default: known = false;
        }
        if (crossing || !known) return Place::crossing;
        if (irregular || covered > 1) return Place::irregular;
        return covered ? Place::inside : Place::outside;
    }

    static Shape outline(const TurnedBox& box) {
        auto result = std::make_unique<OGRPolygon>();
        auto ring = std::make_unique<OGRLinearRing>();
        for (const auto [u, v] : {std::pair{box.left, box.bottom}, {box.right, box.bottom}, {box.right, box.top},
                                  {box.left, box.top}, {box.left, box.bottom}}) {
            const auto at = box.restore(u, v);
            ring->addPoint(at.x, at.y);
        }
        result->addRingDirectly(ring.release());
        return result;
    }

    // The points of a set within the box. Null for other geometry.
    Shape select(const TurnedBox& box) const {
        if (wkbFlatten(shape->getGeometryType()) != wkbMultiPoint) return {};
        auto result = std::make_unique<OGRMultiPoint>();
        for (const auto* point : *shape->toMultiPoint()) {
            const auto at = box.turn(point->getX(), point->getY());
            if (at.x >= box.left && at.x <= box.right && at.y >= box.bottom && at.y <= box.top) result->addGeometry(point);
        }
        return result;
    }

    // Clipping to a box takes one pass over the vertices, while an overlay
    // builds the topology of the whole region first. Null if that fails.
    Shape clip(const Geos& geos, const TurnedBox& box) const {
        Shape turned(shape->clone());
        turned->flattenTo2D();
        // Adjoining areas share their vertices. Put back the exact position of
        // each, so that rounding cannot open a seam between them.
        std::vector<std::pair<std::pair<double, double>, Point>> kept;
        visitCurves(*turned, [&](OGRSimpleCurve& line) {
            for (int i = 0; i < line.getNumPoints(); ++i) {
                const Point from{line.getX(i), line.getY(i)};
                const auto at = box.turn(from.x, from.y);
                line.setPoint(i, at.x, at.y);
                if (at.x >= box.left && at.x <= box.right && at.y >= box.bottom && at.y <= box.top)
                    kept.push_back({{at.x, at.y}, from});
            }
        });
        const auto whole = geos.read(*turned);
        const auto part = geos.own(whole ? GEOSClipByRect_r(geos, whole.get(), box.left, box.bottom, box.right, box.top)
                                         : nullptr);
        if (!part || GEOSGeomTypeId_r(geos, part.get()) == GEOS_GEOMETRYCOLLECTION ||
            GEOSisEmpty_r(geos, part.get()) != 0) return {};
        Shape result(OGRGeometryFactory::createFromGEOS(geos, part.get()));
        std::ranges::sort(kept, {}, [](const auto& item) { return item.first; });
        if (result)
            visitCurves(*result, [&](OGRSimpleCurve& line) {
                for (int i = 0; i < line.getNumPoints(); ++i) {
                    const std::pair position{line.getX(i), line.getY(i)};
                    const auto vertex = std::ranges::lower_bound(kept, position, {}, [](const auto& item) { return item.first; });
                    const auto at = vertex != kept.end() && vertex->first == position
                        ? vertex->second : box.restore(position.first, position.second);
                    line.setPoint(i, at.x, at.y);
                }
            });
        return result;
    }

    std::span<const std::uint8_t> source;
    std::optional<KnownShapes::Summary> known;
    Shape shape;
    GeosShape geographic;
    bool read{};
};

ProjectedCopies projectedCopies(const Geos& geos, const QueryPart& part, LocatedShape& source,
                                const ResourceManager* resources, std::stop_token stop) {
    // Those of a query with a budget are charged to it.
    const bool shared = part.key && !resources;
    if (shared)
        if (auto known = KnownShapes::shared().projected(geos, source.key, part.key)) {
            ProjectedCopies copies;
            copies.geometry.push_back(std::move(known));
            copies.checked = true;
            return copies;
        }
    const auto check = [&](ProjectedCopies& copies) {
        copies.checked = !copies.incomplete && copies.geometry.size() == 1 && copies.valid(geos, copies.geometry.front());
        if (copies.checked && shared && !stop.stop_requested())
            KnownShapes::shared().remember(source.key, part.key, copies.geometry.front().get());
        return copies.checked;
    };
    if (part.projection.metric())
        if (const auto local = source.around(geos, part)) {
            auto copies = projectedCopies(geos, part, *local, resources, stop);
            if (stop.stop_requested() || check(copies)) return copies;
        }
    const auto* whole = source.geometry();
    if (!whole) throw std::invalid_argument("Unreadable chart geometry");
    auto copies = projectedCopies(geos, part, *whole, resources, stop);
    if (shared) check(copies);
    return copies;
}

void addLine(OGRSimpleCurve& line, std::span<const GeoPoint> points) {
    for (const auto point : points) line.addPoint(point.longitude, point.latitude);
}

QueryPart geographicPart(const Geos& geos, const NavigationQuery& query) {
    Shape input;
    auto longitude = query.points.front().longitude;
    auto west = longitude, east = longitude;
    for (const auto point : query.points) {
        longitude = alignedLongitude(point.longitude, longitude);
        west = std::min(west, longitude);
        east = std::max(east, longitude);
    }
    if (east - west >= 360) throw std::invalid_argument("Query geometry spans a complete longitude wrap");
    // Keep the first vertex in the world copy used to compute the extent.
    const GeoPoint centre{query.points.front().longitude, query.points.front().latitude};
    if (query.kind == NavigationQueryKind::point) {
        input = std::make_unique<OGRPoint>(centre.longitude, centre.latitude);
    } else if (query.kind == NavigationQueryKind::polyline) {
        auto line = std::make_unique<OGRLineString>();
        addLine(*line, query.points);
        input = std::move(line);
    } else {
        auto polygon = std::make_unique<OGRPolygon>();
        OGRLinearRing exterior;
        addLine(exterior, query.points);
        exterior.closeRings();
        polygon->addRing(&exterior);
        for (const auto& points : query.holes) {
            OGRLinearRing hole;
            addLine(hole, points);
            hole.closeRings();
            polygon->addRing(&hole);
        }
        input = std::move(polygon);
    }
    QueryPart part{Projection(centre, false), {}, geos.own(nullptr), {}};
    if (!part.projection.map(*input)) throw std::invalid_argument("Unsupported WGS84 query geometry");
    OGREnvelope bounds;
    input->getEnvelope(&bounds);
    part.extent = {bounds.MinX, bounds.MinY, bounds.MaxX, bounds.MaxY};
    // Align candidate polygons with the whole query envelope, including long
    // continuous-world lines whose first vertex is near an envelope edge.
    part.projection = Projection({std::midpoint(bounds.MinX, bounds.MaxX), centre.latitude}, false);
    part.predicate = geos.read(*input);
    if (!part.predicate || GEOSisValid_r(geos, part.predicate.get()) != 1) {
        throw std::invalid_argument("Invalid WGS84 query geometry");
    }
    return part;
}

void addMetricPart(const Geos& geos, std::vector<QueryPart>& parts, GeoPoint centre,
    GeoPoint first, GeoPoint last, double halfLength, double radius, bool nearest) {
    if (parts.size() >= maximumSections) throw std::invalid_argument("Route exceeds the query section limit");
    QueryPart part{Projection(centre, true), metricExtent(centre, halfLength + radius),
                   geos.own(nullptr), {}};
    if (nearest) part.nearestRadius = radius;
    part.edgeTolerance = std::clamp(radius * 0.01, 0.0001, 0.10);
    GeosShape axis = geos.own(nullptr);
    if (nearest || first == last) {
        axis = geos.own(GEOSGeom_createPointFromXY_r(geos, 0, 0));
    } else {
        part.axis = {part.projection.forward(first), part.projection.forward(last)};
        OGRLineString line;
        for (const auto& point : part.axis) line.addPoint(point.x, point.y);
        axis = geos.read(line);
    }
    part.radius = radius;
    if (!axis) throw std::runtime_error("Cannot construct route segment");
    part.predicate = geos.own(GEOSBuffer_r(geos, axis.get(), radius, 48));
    if (!part.predicate) throw std::runtime_error("Cannot construct geographic search corridor");
    if (!nearest && std::abs(centre.latitude) < 75 && part.extent.west > -179 && part.extent.east < 179) {
        // Between a few points the geodesic is close to a straight line in
        // degrees. The margin exceeds that difference and the change in scale.
        const double east = std::cos(centre.latitude * radians) * 111'320, north = 110'570;
        OGRLineString line;
        const auto [a, b] = part.axis;
        for (int i = 0; i <= 8; ++i) {
            const auto point = part.projection.inverse({std::lerp(a.x, b.x, i / 8.), std::lerp(a.y, b.y, i / 8.)});
            line.addPoint(alignedLongitude(point.longitude, centre.longitude) * east, point.latitude * north);
        }
        const auto metricAxis = geos.read(line);
        const auto wide = geos.own(metricAxis ? GEOSBuffer_r(geos, metricAxis.get(), radius * 1.05 + 100, 8) : nullptr);
        Shape degrees(wide ? OGRGeometryFactory::createFromGEOS(geos, wide.get()) : nullptr);
        if (degrees && wkbFlatten(degrees->getGeometryType()) == wkbPolygon) {
            auto* ring = degrees->toPolygon()->getExteriorRing();
            for (int i = 0; i < ring->getNumPoints(); ++i) ring->setPoint(i, ring->getX(i) / east, ring->getY(i) / north);
            auto& box = part.box;
            const double length = std::hypot(b.x - a.x, b.y - a.y);
            box = {centre, length > 0 ? (b.x - a.x) / length : 1, length > 0 ? (b.y - a.y) / length : 0, east / north};
            for (int i = 0; i < ring->getNumPoints(); ++i) {
                const auto at = box.turn(ring->getX(i), ring->getY(i));
                box.left = std::min(box.left, at.x), box.right = std::max(box.right, at.x);
                box.bottom = std::min(box.bottom, at.y), box.top = std::max(box.top, at.y);
            }
            // Its corners reach beyond the extent of the section.
            FeatureQueryExtent around{centre.longitude, centre.latitude, centre.longitude, centre.latitude};
            for (const double u : {box.left, box.right})
                for (const double v : {box.bottom, box.top}) {
                    const auto at = box.restore(u, v);
                    around = {std::min(around.west, at.x), std::min(around.south, at.y),
                              std::max(around.east, at.x), std::max(around.north, at.y)};
                }
            part.projection.prepare(around);
            part.strip = geos.read(*degrees);
            if (part.strip) part.preparedStrip = {GEOSPrepare_r(geos, part.strip.get()), {geos}};
            if (part.preparedStrip) {
                Xxh64 hash;
                for (const double value : {centre.longitude, centre.latitude, first.longitude, first.latitude,
                                           last.longitude, last.latitude, radius}) hash.add(&value, sizeof(value));
                part.key = hash.value() | 1;
            }
        }
    }
    parts.push_back(std::move(part));
}

std::vector<QueryPart> queryParts(const Geos& geos, const NavigationQuery& query,
                                  ResourceReservation& working, std::stop_token stop) {
    std::vector<QueryPart> parts;
    if (query.kind == NavigationQueryKind::nearest) {
        addMetricPart(geos, parts, query.points.front(), query.points.front(), query.points.front(),
                      0, query.radiusMetres, true);
    } else if (query.kind != NavigationQueryKind::corridor) {
        parts.push_back(geographicPart(geos, query));
    } else {
        if (!query.segmentRadii.empty() &&
            (query.segmentRadii.size() + 1 != query.points.size() ||
             !std::ranges::all_of(query.segmentRadii, [](double r) { return r > 0 && r <= 100000; })))
            throw std::invalid_argument("Invalid swept path radii");
        double previousLongitude = query.points.front().longitude;
        for (std::size_t i = 1; i < query.points.size() && !stop.stop_requested(); ++i) {
            const auto from = query.points[i - 1];
            const auto to = query.points[i];
            const auto leg = geodesicInverse(from, to);
            const auto sections = std::max(1u, static_cast<unsigned>(std::ceil(leg.distanceMetres / corridorSectionMetres)));
            const auto length = leg.distanceMetres / sections;
            auto first = from;
            for (unsigned section = 0; section < sections && !stop.stop_requested(); ++section) {
                if (!working.tryGrow(16U << 10, Priority::visibleChart)) {
                    throw ResourcePressure("Cannot reserve route corridor geometry");
                }
                const auto midpoint = geodesicDirect(from, leg.initialBearingDegrees, (section + 0.5) * length);
                const auto last = section + 1 == sections ? to :
                    geodesicDirect(from, leg.initialBearingDegrees, (section + 1) * length);
                auto centre = midpoint;
                centre.longitude = alignedLongitude(midpoint.longitude, previousLongitude);
                previousLongitude = centre.longitude;
                addMetricPart(geos, parts, centre, first, last, length / 2,
                              query.segmentRadii.empty() ? query.radiusMetres : query.segmentRadii[i-1], false);
                const auto axis = geodesicInverse(first, last);
                addWindows(parts.back().windows, first, axis.initialBearingDegrees, axis.distanceMetres,
                           query.segmentRadii.empty() ? query.radiusMetres : query.segmentRadii[i-1]);
                first = last;
            }
        }
    }
    return parts;
}

FeatureQueryExtent combinedExtent(const std::vector<QueryPart>& parts) {
    auto extent = parts.front().extent;
    for (const auto& part : parts) {
        extent.west = std::min(extent.west, part.extent.west);
        extent.east = std::max(extent.east, part.extent.east);
        extent.south = std::min(extent.south, part.extent.south);
        extent.north = std::max(extent.north, part.extent.north);
    }
    return wrappedExtent(extent);
}

void issue(NavigationQueryResult& result, NavigationQueryIssue issue) {
    if (std::ranges::find(result.issues, issue) == result.issues.end()) result.issues.push_back(issue);
}

ProjectedCopies checkProjection(const Geos& geos, const QueryPart& part, LocatedShape& shape,
                                const ResourceManager* resources, NavigationQueryResult& result,
                                std::stop_token stop) {
    try {
        return projectedCopies(geos, part, shape, resources, stop);
    } catch (const SourceProjectionLimit&) {
        issue(result, NavigationQueryIssue::metricProjectionLimit);
    } catch (const ResourcePressure&) {
        issue(result, NavigationQueryIssue::resourcePressure);
    } catch (const std::invalid_argument&) {
        issue(result, NavigationQueryIssue::invalidGeometry);
    }
    return {{}, {}, true};
}

bool hasType(const FeatureSearchResult& feature, std::initializer_list<std::string_view> types) {
    return std::ranges::any_of(types, [&](auto type) { return type == feature.type || type == feature.sourceType; });
}

// S-57 and S-101 classes that a routing decision can depend on.
constexpr std::string_view routingClasses[] = {
    "OSPARE", "OffshoreProductionArea", "DMPGRD", "DumpingGround", "OFSPLF", "OffshorePlatform", "CAUSWY",
    "Causeway", "FLODOC", "FloatingDock", "MORFAC", "MooringWarpingFacility", "COALNE", "Coastline", "GATCON",
    "Gate", "LOKBSN", "LockBasin", "DAMCON", "Dam", "SLCONS", "ShorelineConstruction", "PONTON", "Pontoon",
    "HULKES", "Hulk", "LNDARE", "LandArea", "DEPARE", "DepthArea", "DRGARE", "DredgedArea", "DEPCNT",
    "DepthContour", "SOUNDG", "Sounding", "UWTROC", "UnderwaterAwashRock", "WRECKS", "Wreck", "OBSTRN",
    "Obstruction", "UNSARE", "UnsurveyedArea", "CTNARE", "CautionArea", "RESARE", "RestrictedArea",
    "RestrictedAreaNavigational", "PRCARE", "PrecautionaryArea", "MIPARE", "MilitaryPracticeArea", "FSHZNE",
    "FisheryZone", "TSEZNE", "TrafficSeparationZone", "TSSBND", "TrafficSeparationSchemeBoundary", "TSSCRS",
    "TrafficSeparationSchemeCrossing", "TSSLPT", "TrafficSeparationSchemeLanePart", "TSSRON",
    "TrafficSeparationSchemeRoundabout", "TSELNE", "TrafficSeparationLine", "FAIRWY", "Fairway", "NAVLNE",
    "NavigationLine", "RECTRC", "RecommendedTrack", "ISTZNE", "InshoreTrafficZone", "BRIDGE", "Bridge",
    "BridgeArea", "SpanFixed", "SpanOpening", "CBLOHD", "CableOverhead", "PYLONS", "PylonBridgeSupport",
    "PIPOHD", "PipelineOverhead", "CONVYR", "Conveyor", "RUNWAY", "Runway", "DRYDOC", "DryDock", "ACHARE",
    "AnchorageArea", "ACHBRT", "AnchorBerth", "SBDARE", "SeabedArea", "M_QUAL", "QualityOfBathymetricData",
    "M_ACCY", "QualityOfSurvey", "QualityOfNonBathymetricData", "M_SDAT", "SoundingDatum", "M_VDAT",
    "VerticalDatum", "M_COVR", "DataCoverage",
};

bool routeRelevant(const FeatureSearchResult& f) {
    return std::ranges::any_of(routingClasses, [&](auto type) { return type == f.type || type == f.sourceType; });
}

bool bathymetricDanger(const FeatureSearchResult& f) {
    return hasType(f, {"UWTROC", "UnderwaterAwashRock", "WRECKS", "Wreck", "OBSTRN", "Obstruction"});
}

bool relevant(const FeatureSearchResult& f, NavigationSubset subset) {
    using enum NavigationSubset;
    switch (subset) {
    case full: return true;
    case coverage: return false;
    case areas: return hasType(f, {"DEPARE", "DepthArea", "DRGARE", "DredgedArea"});
    case nearbyDepth: return bathymetricDanger(f) || hasType(f, {"SOUNDG", "Sounding"});
    case barriers:
    case waterPath:
        if (hasType(f, {"LOKBSN", "LockBasin", "DAMCON", "Dam", "GATCON", "Gate",
                        "SLCONS", "ShorelineConstruction"})) return true;
        [[fallthrough]];
    case shore: return hasType(f, {"LNDARE", "LandArea", "COALNE", "Coastline"});
    }
    return false;
}

bool restrictionIncludesProhibition(const FeatureAttribute* restrictions, bool inland) {
    return encodedObservationCode(restrictions ? &restrictions->value() : nullptr, [inland](std::int64_t code) {
        if (inland) {
            // Inland ENC 2.4 defines a separate enumeration for lowercase restrn.
            switch (code) {
            case 1: case 7: case 13: case 14: case 28: case 29: case 30:
            case 31: case 33: case 35: case 38:
                return true;
            default:
                return false;
            }
        }
        switch (code) {
        case 1:  // Anchoring prohibited.
        case 3:  // Fishing prohibited.
        case 5:  // Trawling prohibited.
        case 7:  // Entry prohibited.
        case 9:  // Dredging prohibited.
        case 11: // Diving prohibited.
        case 13: // No wake.
        case 14: // Area to be avoided.
        case 16: // Discharging prohibited.
        case 18: // Industrial or mineral exploration prohibited.
        case 20: // Drilling prohibited.
        case 23: // Cargo transhipment prohibited.
            return true;
        default:
            return false;
        }
    });
}

void classify(const NavigationQuery& query, NavigationMatch& match) {
    using enum NavigationFeatureRole;
    const auto& feature = match.feature;
    const auto& record = match.record;
    const auto* restrictions = chartAttribute(record, {"RESTRN", "restriction"});
    const auto* inlandRestrictions = chartAttribute(record, {"restrn", "inlandRestrictionCode"});
    if (hasType(feature, {"LNDARE", "LandArea"})) match.roles.push_back(land);
    if (bathymetricDanger(feature)) match.roles.push_back(underwaterDanger);
    if (restrictions || inlandRestrictions ||
        hasType(feature, {"RESARE", "RestrictedArea", "RestrictedAreaNavigational", "CTNARE", "CautionArea"})) {
        match.roles.push_back(restrictedArea);
    }
    if (restrictionIncludesProhibition(restrictions, false) ||
        (inlandEncProfileVersion(match.dataset.metadata) == "2.4" &&
         restrictionIncludesProhibition(inlandRestrictions, true))) {
        match.roles.push_back(prohibitedArea);
    }
    if (hasType(feature, {"ACHARE", "AnchorageArea", "ACHBRT", "AnchorBerth"})) match.roles.push_back(anchorage);
    if (hasType(feature, {"BRIDGE", "Bridge", "BridgeArea", "SpanFixed", "SpanOpening", "CBLOHD", "CableOverhead", "PIPOHD", "PipelineOverhead"})) {
        match.roles.push_back(overhead);
    }
    if (hasType(feature, {"TSEZNE", "TSSBND", "TSSCRS", "TSSLPT", "TSSRON", "TSELNE",
        "TrafficSeparationZone", "TrafficSeparationLine", "TrafficSeparationSchemeBoundary",
        "TrafficSeparationSchemeCrossing", "TrafficSeparationSchemeLanePart", "TrafficSeparationSchemeRoundabout"})) {
        match.roles.push_back(trafficSeparation);
    }
    if (hasType(feature, {"M_SDAT", "SoundingDatum", "M_VDAT", "VerticalDatum"})) match.roles.push_back(datum);
    if (hasType(feature, {"M_QUAL", "QualityOfBathymetricData", "M_ACCY", "QualityOfSurvey",
                         "QualityOfNonBathymetricData", "UNSARE", "UnsurveyedArea"})) match.roles.push_back(quality);
    const auto waterLevel = chartNumber(chartAttribute(record, {"WATLEV", "waterLevelEffect"}));
    bool drying = waterLevel && (*waterLevel == 4 || *waterLevel == 5);
    for (const auto& observation : match.chartedValues) {
        if (observation.kind == ChartedValueKind::depthAreaLimits) {
            match.roles.push_back(depthArea);
            drying |= observation.value && *observation.value < 0;
            if (query.shallowDepthMetres && observation.value &&
                chartMetres(*observation.value, observation.units).value_or(std::numeric_limits<double>::infinity()) <
                    *query.shallowDepthMetres) match.roles.push_back(shallowDepthArea);
        }
    }
    if (drying) match.roles.push_back(dryingArea);
    if (match.roles.empty()) match.roles.push_back(other);
}

bool matchesPoint(const Geos& geos, const QueryPart& part, GeoPoint point) {
    if (!overlaps(part.extent, {point.longitude, point.latitude, point.longitude, point.latitude})) return false;
    if (part.nearestRadius) {
        const auto projected = part.projection.forward(point);
        return std::hypot(projected.x, projected.y) <= *part.nearestRadius;
    }
    auto chartPoint = OGRPoint(point.longitude, point.latitude);
    const auto position = projected(geos, part, chartPoint);
    return position && GEOSIntersects_r(geos, part.predicate.get(), position.get()) == 1;
}

// Supplementary grids remain inspectable, but cannot supply charted depths.
bool modeled(const ChartFeature& record) {
    if (!record.sourceType.starts_with("osea:")) return false;
    const auto* kind = featureAttribute(record.sourceAttributes, "osea:kind");
    return kind && attributeText(*kind) == "modeled";
}

void appendSoundings(const Geos& geos, const std::vector<QueryPart>& parts, const OGRGeometry& geometry,
    std::vector<ChartedValue>& values) {
    switch (wkbFlatten(geometry.getGeometryType())) {
    case wkbPoint: {
        const auto& point = *geometry.toPoint();
        const GeoPoint position{point.getX(), point.getY()};
        if (std::ranges::none_of(parts, [&](const auto& part) { return matchesPoint(geos, part, position); })) return;
        const auto known = point.Is3D() && std::isfinite(point.getZ());
        values.push_back({known ? ChartedValueKind::sounding : ChartedValueKind::unknownDepth,
            known ? std::optional{point.getZ()} : std::nullopt, {}, position, {}, {}, "Z", false, true, {}});
        break;
    }
    case wkbMultiPoint:
    case wkbGeometryCollection:
        for (const auto* part : *geometry.toGeometryCollection()) appendSoundings(geos, parts, *part, values);
        break;
    default:
        break;
    }
}

void observations(const Geos& geos, const std::vector<QueryPart>& parts, const OGRGeometry& geometry,
                  NavigationMatch& match) {
    auto& values = match.chartedValues;
    if (hasType(match.feature, {"SOUNDG", "Sounding"}) && !modeled(match.record))
        appendSoundings(geos, parts, geometry, values);
    // Without one in reach, the sounding itself counts as an unknown depth.
    if (values.empty()) values = chartedValues(match.feature, match.record);
}

std::optional<GeoPoint> geoPoint(const Geos& geos, const Projection& projection, const GEOSGeometry* point) {
    double x{}, y{};
    if (!point || !GEOSGeomGetX_r(geos, point, &x) || !GEOSGeomGetY_r(geos, point, &y)) return {};
    return projection.inverse({x, y});
}

// Chart limits often run along each other. An overlay of these is slow, so
// first look for a chart that contains the whole section.
bool contains(const Geos& geos, const GEOSGeometry* area, const GEOSGeometry* section) {
    return area && section && GEOSCovers_r(geos, area, section) == 1;
}

GeosShape combine(const Geos& geos, GeosShape previous, const GEOSGeometry* next) {
    return previous ? geos.own(GEOSUnion_r(geos, previous.get(), next))
                    : geos.own(GEOSGeom_clone_r(geos, next));
}

void addCoverage(const Geos& geos, std::vector<QueryPart>& parts, const IndexedFeature& candidate,
                 NavigationQueryResult& result, ResourceReservation& working, const ResourceManager* resources,
                 std::stop_token stop) {
    LocatedShape shape(geos, candidate.geometry);
    if (!shape || !candidate.summary.extent) {
        issue(result, NavigationQueryIssue::uncertainCoverage);
        return;
    }
    auto details = candidate.details();
    if (!details.dataset.recordCount) {
        issue(result, NavigationQueryIssue::uncertainCoverage);
        return;
    }
    // The OSEA rectangle controls drawing only. It provides no evidence
    // of hydrographic survey coverage for a navigation query.
    if (candidate.summary.sourceType == "osea:DataCoverage") return;
    bool exclusion = false;
    if (candidate.summary.sourceType == "M_COVR") {
        const auto* source = chartAttribute(details.record, {"CATCOV", "categoryOfCoverage"});
        const auto category = chartNumber(source);
        if (!category || (*category != 1 && *category != 2)) {
            issue(result, NavigationQueryIssue::uncertainCoverage);
            return;
        }
        exclusion = *category == 2;
    }
    const auto source = std::ranges::find(result.coverageSources, details.dataset.version, &StoredDatasetMetadata::version);
    auto index = static_cast<std::size_t>(source - result.coverageSources.begin());
    for (auto& part : parts) {
        if (stop.stop_requested()) return;
        if (candidate.summary.extent && !overlaps(part.extent, *candidate.summary.extent)) continue;
        const auto projected = checkProjection(geos, part, shape, resources, result, stop);
        if (stop.stop_requested()) return;
        if (projected.incomplete) issue(result, NavigationQueryIssue::uncertainCoverage);
        for (const auto& polygon : projected.geometry) {
            if (!projected.valid(geos, polygon)) {
                issue(result, NavigationQueryIssue::uncertainCoverage);
                continue;
            }
            const auto intersects = GEOSIntersects_r(geos, part.predicate.get(), polygon.get());
            if (intersects == 2) issue(result, NavigationQueryIssue::uncertainCoverage);
            if (intersects != 1) continue;
            if (index >= maximumCoverageSources) {
                issue(result, NavigationQueryIssue::uncertainCoverage);
                return;
            }
            if (index == result.coverageSources.size()) result.coverageSources.push_back(std::move(details.dataset));
            auto [it, _] = part.coverage.try_emplace(index,
                CoverageGeometry{geos.own(nullptr), geos.own(nullptr)});
            auto& selected = exclusion ? it->second.negative : it->second.positive;
            if (contains(geos, selected.get(), part.predicate.get())) continue;
            const bool whole = contains(geos, polygon.get(), part.predicate.get());
            auto clipped = geos.own(whole ? GEOSGeom_clone_r(geos, part.predicate.get())
                                          : GEOSIntersection_r(geos, part.predicate.get(), polygon.get()));
            if (!clipped) {
                issue(result, NavigationQueryIssue::uncertainCoverage);
                continue;
            }
            const auto coordinates = GEOSGetNumCoordinates_r(geos, clipped.get());
            if (coordinates < 0 || !working.tryGrow(static_cast<std::size_t>(coordinates) * 96 + 512, Priority::visibleChart)) {
                issue(result, NavigationQueryIssue::resourcePressure);
                issue(result, NavigationQueryIssue::uncertainCoverage);
                continue;
            }
            selected = whole ? std::move(clipped) : combine(geos, std::move(selected), clipped.get());
            if (!selected) issue(result, NavigationQueryIssue::uncertainCoverage);
        }
    }
}

void finishCoverage(const Geos& geos, const std::vector<QueryPart>& parts, NavigationQueryResult& result,
                    std::stop_token stop) {
    bool gap = false, covered = false;
    std::vector<bool> sourceCovered(result.coverageSources.size());
    for (const auto& part : parts) {
        if (stop.stop_requested()) return;
        auto available = geos.own(nullptr);
        bool whole = false;
        for (const auto& [index, shapes] : part.coverage) {
            if (stop.stop_requested()) return;
            if (!shapes.positive) continue;
            auto effective = shapes.negative
                ? geos.own(GEOSDifference_r(geos, shapes.positive.get(), shapes.negative.get()))
                : geos.own(GEOSGeom_clone_r(geos, shapes.positive.get()));
            if (!effective) {
                issue(result, NavigationQueryIssue::uncertainCoverage);
                continue;
            }
            if (GEOSisEmpty_r(geos, effective.get()) == 1) continue;
            sourceCovered[index] = true;
            if (whole) continue;
            whole = contains(geos, effective.get(), part.predicate.get());
            available = whole ? std::move(effective) : combine(geos, std::move(available), effective.get());
            if (!available) issue(result, NavigationQueryIssue::uncertainCoverage);
        }
        covered |= available && GEOSisEmpty_r(geos, available.get()) == 0;
        if (whole) continue;
        const auto missing = available
            ? geos.own(GEOSDifference_r(geos, part.predicate.get(), available.get()))
            : geos.own(GEOSGeom_clone_r(geos, part.predicate.get()));
        if (!missing) {
            issue(result, NavigationQueryIssue::uncertainCoverage);
            continue;
        }
        if (GEOSisEmpty_r(geos, missing.get()) == 1) continue;
        gap = true;
        const auto point = geos.own(GEOSPointOnSurface_r(geos, missing.get()));
        if (const auto position = geoPoint(geos, part.projection, point.get())) result.coverageGaps.push_back(*position);
    }
    for (auto index = result.coverageSources.size(); index > 0; --index) {
        if (!sourceCovered[index - 1]) {
            result.coverageSources.erase(result.coverageSources.begin() + index - 1);
        } else if (isInlandEnc(result.coverageSources[index - 1].metadata)) {
            // The current GDAL dictionary omits some Inland ENC classes and
            // fields, including information needed for route restrictions.
            issue(result, NavigationQueryIssue::incompleteModel);
        }
    }
    std::ranges::sort(result.coverageSources, [](const auto& a, const auto& b) {
        const auto rank = [](const auto& source) {
            const auto& metadata = source.metadata;
            return std::tuple{metadata.compilationScale ? metadata.compilationScale : std::numeric_limits<unsigned>::max(),
                              -static_cast<std::int64_t>(metadata.usageBand), metadata.cell,
                              source.version.source, source.version.member};
        };
        return rank(a) < rank(b);
    });
    if (gap) issue(result, NavigationQueryIssue::coverageGap);
    if (std::ranges::find(result.issues, NavigationQueryIssue::uncertainCoverage) == result.issues.end()) {
        result.coverage = gap ? (covered ? NavigationCoverageStatus::partial : NavigationCoverageStatus::uncovered)
                              : NavigationCoverageStatus::covered;
    }
}

bool invertMetricGeometry(OGRGeometry& shape, const Projection& projection) {
    const auto inverseCurve = [&](OGRSimpleCurve& line) {
        for (int i = 0; i < line.getNumPoints(); ++i) {
            const auto point = projection.inverse({line.getX(i), line.getY(i)});
            line.setPoint(i, point.longitude, point.latitude);
        }
    };
    switch (wkbFlatten(shape.getGeometryType())) {
    case wkbPoint: {
        auto* point = shape.toPoint();
        const auto geo = projection.inverse({point->getX(), point->getY()});
        point->setX(geo.longitude);
        point->setY(geo.latitude);
        return true;
    }
    case wkbLineString:
        inverseCurve(*shape.toLineString());
        return true;
    case wkbPolygon: {
        auto* polygon = shape.toPolygon();
        if (auto* ring = polygon->getExteriorRing()) inverseCurve(*ring);
        for (int i = 0; i < polygon->getNumInteriorRings(); ++i) inverseCurve(*polygon->getInteriorRing(i));
        return true;
    }
    case wkbMultiPoint:
    case wkbMultiLineString:
    case wkbMultiPolygon:
    case wkbGeometryCollection:
        return std::ranges::all_of(*shape.toGeometryCollection(), [&](auto* part) {
            return invertMetricGeometry(*part, projection);
        });
    default:
        return false;
    }
}

bool metadataAssociation(const ResolvedFeatureLink& link) {
    const auto& input = link.link;
    const std::string_view layer = link.target ? link.target->sourceType : input.targetLayer.text();
    return input.kind == RecordKind::spatial ||
        (input.kind == RecordKind::information && (input.association == "SpatialAssociation" || layer == "SpatialQuality")) ||
        (input.kind == RecordKind::feature && (layer == "QualityOfSurvey" || layer == "M_SREL"));
}

struct MetadataAssociations {
    // Direct quality records occupy a prefix. The remaining records correspond
    // to spatial primitives in shapes and may be inherited only through one key.
    std::vector<ChartFeature> records;
    std::vector<GeosShape> shapes;
    std::vector<OGREnvelope> bounds;
    std::size_t direct{};
    double reference{};
    bool complete{true};

    bool select(const Geos& geos, const OGRGeometry& subject, MetadataQuery& query) const {
        query.associated = std::span(records).first(direct);
        query.spatialRecord.reset();
        if (shapes.empty()) return complete;
        const auto unwrapped = unwrapSpatialGeometry(subject, reference);
        const auto geometry = unwrapped ? geos.read(*unwrapped) : geos.own(nullptr);
        if (!geometry) return false;
        OGREnvelope around;
        unwrapped->getEnvelope(&around);
        std::optional<std::size_t> selected;
        bool partial{};
        const auto dimension = subject.getDimension();
        for (std::size_t i = 0; i < shapes.size(); ++i) {
            // A boundary has hundreds of edges and few of them are near.
            if (!shapes[i] || !bounds[i].Intersects(around)) continue;
            const auto covers = GEOSCovers_r(geos, shapes[i].get(), geometry.get());
            if (covers == 2) return false;
            if (covers == 1) {
                if (selected) return false;
                selected = i;
            } else if (dimension > 0 && GEOSGeom_getDimensions_r(geos, shapes[i].get()) >= dimension) {
                // A partial line/area overlap cannot describe the entire
                // subject. A line merely touching a boundary vertex does not
                // qualify the rest of that subject.
                const auto relation = GEOSRelatePattern_r(geos, shapes[i].get(), geometry.get(),
                                                          dimension == 1 ? "1********" : "2********");
                partial |= relation != 0;
            }
        }
        if (!selected) return complete && !partial;
        const auto& record = records[direct + *selected];
        query.associated = records;
        query.spatialRecord = ChartRecordKey{record.kind, record.sourceId, record.sourceType};
        return complete && !partial;
    }
};

// GDAL's S-57 Edge WKB contains the intermediate vertices only. A straight
// segment has no WKB at all. Restore both TOPI endpoints in the same snapshot
// before testing an edge's quality against the query geometry.
struct EdgeNodes {
    std::map<std::string, GeoPoint> positions;

    void preload(std::span<const ChartFeature> edges, const FeatureStore& store, const DatasetVersionRef& version,
                 ResourceReservation& scratch, std::stop_token stop) {
        std::vector<ChartRecordKey> keys;
        std::set<std::string> seen;
        auto read = [&] {
            for (auto& node : store.metadataRecords(version, keys, scratch, stop)) {
                auto geometry = node ? parseShape(node->geometry) : nullptr;
                if (!geometry || wkbFlatten(geometry->getGeometryType()) != wkbPoint) continue;
                const auto* point = geometry->toPoint();
                if (std::abs(point->getX()) <= 180 && std::abs(point->getY()) <= 90)
                    positions.emplace(node->sourceId, GeoPoint{point->getX(), point->getY()});
            }
            keys.clear();
        };
        for (const auto& edge : edges) {
            if (stop.stop_requested()) return;
            if (edge.sourceType != "Edge" || !featureAttribute(edge.sourceAttributes, "RCNM")) continue;
            for (auto key : {"NAME_RCID_0", "NAME_RCID_1"}) {
                const auto* value = featureAttribute(edge.sourceAttributes, key);
                if (!value) continue;
                const auto id = attributeText(*value);
                if (id.empty() || id.size() > 10 || !seen.emplace(id).second) continue;
                keys.push_back({RecordKind::spatial, "ConnectedNode:" + id, "ConnectedNode"});
                if (keys.size() == 64) read();
            }
        }
        if (!keys.empty()) read();
    }

    Shape assemble(const ChartFeature& edge) const {
        GeoPoint endpoints[2]{};
        bool found[2]{};
        for (const auto* suffix : {"_0", "_1"}) {
            const auto read = [&](std::string key) {
                const auto* value = featureAttribute(edge.sourceAttributes, key + suffix);
                return value ? attributeText(*value) : std::string{};
            };
            const auto role = read("TOPI");
            const auto id = read("NAME_RCID");
            if ((role != "1" && role != "2") || read("NAME_RCNM") != "120" || id.empty()) return {};
            const auto index = role == "1" ? 0 : 1;
            if (found[index]) return {};
            const auto name = "ConnectedNode:" + id;
            auto it = positions.find(name);
            if (it == positions.end()) return {};
            endpoints[index] = it->second;
            found[index] = true;
        }
        auto line = std::make_unique<OGRLineString>();
        line->addPoint(endpoints[0].longitude, endpoints[0].latitude);
        if (!edge.geometry.empty()) {
            const auto interior = parseShape(edge.geometry);
            if (!interior || wkbFlatten(interior->getGeometryType()) != wkbLineString) return {};
            line->addSubLineString(interior->toLineString());
        }
        line->addPoint(endpoints[1].longitude, endpoints[1].latitude);
        if (!line->IsValid()) return {};
        return line;
    }
};

MetadataAssociations metadataAssociations(const Geos& geos, const FeatureStore& store, const NavigationMatch& match,
    FeatureQueryExtent extent, ResourceReservation& scratch, NavigationQueryResult& result, std::stop_token stop) {
    // Cells can have hundreds of boundary segments for one depth area.
    // Keep the separate limit on direct metadata and other associations.
    // A single Hudson River RESARE has over 1,200 distinct edges. Keep
    // the workspace reservation and node checks for every edge, including
    // those beyond the usual limit, so endpoint surveys can finish.
    const std::size_t edgeLimit = match.feature.sourceType == "RESARE" ? 2048 : 1024;
    std::size_t edges{}, others{};
    MetadataAssociations associated;
    associated.reference = std::midpoint(extent.west, extent.west <= extent.east ? extent.east : extent.east + 360);
    std::set<std::tuple<RecordKind, std::string, std::string>> seen;
    std::vector<ChartRecordKey> keys;
    auto read = [&] {
        try {
            for (auto& record : store.metadataRecords(match.dataset.version, keys, scratch, stop)) {
                if (record) associated.records.push_back(std::move(*record));
                else associated.complete = false;
            }
        } catch (const ResourcePressure&) {
            issue(result, NavigationQueryIssue::resourcePressure);
            associated.complete = false;
        } catch (const std::runtime_error&) {
            associated.complete = false;
        }
        keys.clear();
    };
    for (const auto& link : match.links) {
        if (stop.stop_requested()) {
            associated.complete = false;
            break;
        }
        if (!metadataAssociation(link)) continue;
        if (link.resolution != LinkResolution::resolved || !link.target) {
            associated.complete = false;
            continue;
        }
        const auto& key = *link.target;
        if (!seen.emplace(key.kind, key.sourceType, key.sourceId).second) continue;
        const bool edge = match.dataset.metadata.standard == EncStandard::s57 &&
            key.kind == RecordKind::spatial && key.sourceType == "Edge";
        if (edge ? ++edges > edgeLimit : ++others > 8) {
            if (edge) issue(result, NavigationQueryIssue::resourcePressure);
            associated.complete = false;
            break;
        }
        keys.push_back(key);
        if (keys.size() == 64) read();
    }
    if (!keys.empty()) read();
    const auto split = std::stable_partition(associated.records.begin(), associated.records.end(), [](const auto& record) {
        return record.kind != RecordKind::spatial;
    });
    associated.direct = static_cast<std::size_t>(split - associated.records.begin());
    EdgeNodes nodes;
    if (match.dataset.metadata.standard == EncStandard::s57) {
        try {
            nodes.preload({split, associated.records.end()}, store, match.dataset.version, scratch, stop);
        } catch (const ResourcePressure&) {
            issue(result, NavigationQueryIssue::resourcePressure);
            associated.complete = false;
        } catch (const std::runtime_error&) {
            associated.complete = false;
        }
    }
    for (auto record = split; record != associated.records.end(); ++record) {
        if (stop.stop_requested()) {
            associated.complete = false;
            break;
        }
        Shape geometry;
        if (match.dataset.metadata.standard == EncStandard::s57 && record->sourceType == "Edge" &&
            featureAttribute(record->sourceAttributes, "RCNM")) {
            try {
                geometry = nodes.assemble(*record);
            } catch (const ResourcePressure&) {
                issue(result, NavigationQueryIssue::resourcePressure);
            } catch (const std::runtime_error&) {
                associated.complete = false;
            }
        } else {
            geometry = parseShape(record->geometry);
        }
        const auto unwrapped = geometry ? unwrapSpatialGeometry(*geometry, associated.reference) : nullptr;
        auto shape = unwrapped ? geos.read(*unwrapped) : geos.own(nullptr);
        associated.complete &= static_cast<bool>(shape);
        associated.shapes.push_back(std::move(shape));
        unwrapped ? unwrapped->getEnvelope(&associated.bounds.emplace_back()) : void(associated.bounds.emplace_back());
    }
    if (!associated.complete) issue(result, NavigationQueryIssue::incompleteAttributes);
    return associated;
}

bool addGeometryMetadata(const Geos& geos, const std::vector<QueryPart>& parts, LocatedShape& shape,
    const SpatialMetadataResolver& resolver, MetadataQuery metadata, const MetadataAssociations& associated,
    bool& associationsComplete, const NavigationQuery& query, NavigationMatch& match, NavigationQueryResult& result,
    std::stop_token stop) {
    if (query.kind == NavigationQueryKind::point || match.nearestPoint) {
        const auto point = match.nearestPoint ? *match.nearestPoint : query.points.front();
        const OGRPoint subject(point.longitude, point.latitude);
        associationsComplete = associated.select(geos, subject, metadata);
        auto resolved = resolver.at(point, metadata);
        resolved.incomplete |= !associationsComplete;
        if (!match.reservation.tryGrow(spatialMetadataBytes(resolved))) {
            issue(result, NavigationQueryIssue::resourcePressure);
            return false;
        }
        match.metadataRegions.push_back({{}, std::move(resolved)});
        return true;
    }

    bool complete = true;
    const auto visit = [&](const OGRGeometry& geographic) {
        const bool selected = associated.select(geos, geographic, metadata);
        associationsComplete &= selected;
        return resolver.visitGeometry(geographic, [&](const OGRGeometry& piece, const SpatialMetadata& resolved) {
            constexpr std::size_t maximumPieces = 64;
            if (match.metadataRegions.size() == maximumPieces) {
                complete = false;
                return;
            }
            if (!match.reservation.tryGrow(spatialMetadataBytes(resolved) + piece.WkbSize())) {
                issue(result, NavigationQueryIssue::resourcePressure);
                complete = false;
                return;
            }
            std::vector<std::uint8_t> wkb(piece.WkbSize());
            if (piece.exportToWkb(wkbNDR, wkb.data(), wkbVariantIso) == OGRERR_NONE) {
                auto& saved = match.metadataRegions.emplace_back(NavigationMetadataRegion{std::move(wkb), resolved});
                saved.metadata.incomplete |= !selected;
            } else {
                complete = false;
            }
        }, metadata, stop);
    };
    // A corridor describes a geographic footprint, which can include the
    // same water on several legs. Dissolve the overlaps before partitioning
    // it into metadata pieces. Keep each section's local metric predicate.
    const bool mergeSections = query.kind == NavigationQueryKind::corridor && parts.size() > 1;
    const auto extent = combinedExtent(parts);
    const double longitude = std::midpoint(extent.west, extent.east + (extent.west > extent.east ? 360 : 0));
    std::vector<GeosShape> sections;
    std::size_t sectionVertices{};
    ResourceReservation workspace;
    if (mergeSections && query.resources) {
        auto admitted = query.resources->tryReserve(ResourceKind::query, 1, Priority::visibleChart);
        if (!admitted) {
            issue(result, NavigationQueryIssue::resourcePressure);
            return false;
        }
        workspace = std::move(*admitted);
    }
    for (const auto& part : parts) {
        if (stop.stop_requested()) return false;
        if (match.feature.extent && !overlaps(part.extent, *match.feature.extent)) continue;
        const auto projected = checkProjection(geos, part, shape, query.resources.get(), result, stop);
        complete &= !projected.incomplete;
        for (const auto& geometry : projected.geometry) {
            if (!projected.valid(geos, geometry)) continue;
            const auto clipped = geos.own(GEOSIntersection_r(geos, part.predicate.get(), geometry.get()));
            if (!clipped) {
                complete = false;
                continue;
            }
            if (GEOSisEmpty_r(geos, clipped.get()) == 1) continue;
            const Shape geographic(OGRGeometryFactory::createFromGEOS(geos, clipped.get()));
            if (!geographic || (part.projection.metric() && !invertMetricGeometry(*geographic, part.projection))) {
                complete = false;
                continue;
            }
            if (!mergeSections) {
                complete = visit(*geographic) && complete;
                continue;
            }
            const auto coordinates = GEOSGetNumCoordinates_r(geos, clipped.get());
            if (coordinates < 0 || static_cast<std::size_t>(coordinates) > maximumProjectedVertices - sectionVertices) {
                return false;
            }
            // Retain the geographic copy and reserve temporary union work.
            if (!workspace.tryGrow(512 + 256 * static_cast<std::size_t>(coordinates), Priority::visibleChart)) {
                issue(result, NavigationQueryIssue::resourcePressure);
                return false;
            }
            sectionVertices += static_cast<std::size_t>(coordinates);
            const auto aligned = unwrapSpatialGeometry(*geographic, longitude);
            auto retained = aligned ? geos.read(*aligned) : geos.own(nullptr);
            // Narrow parts can cross themselves after the projection. A union
            // would fail and leave the whole feature without its metadata.
            if (retained && GEOSisValid_r(geos, retained.get()) != 1)
                retained = geos.own(GEOSMakeValid_r(geos, retained.get()));
            if (retained) sections.push_back(std::move(retained));
            else complete = false;
        }
    }
    if (mergeSections && !sections.empty() && !stop.stop_requested()) {
        std::vector<GEOSGeometry*> owned;
        owned.reserve(sections.size());
        for (auto& section : sections) owned.push_back(section.release());
        const auto collection = geos.own(GEOSGeom_createCollection_r(geos, GEOS_GEOMETRYCOLLECTION,
                                                                    owned.data(), owned.size()));
        const auto dissolved = geos.own(collection ? GEOSUnaryUnion_r(geos, collection.get()) : nullptr);
        const Shape geographic(dissolved ? OGRGeometryFactory::createFromGEOS(geos, dissolved.get()) : nullptr);
        if (!geographic) return false;
        complete = visit(*geographic) && complete;
    }
    return complete && !match.metadataRegions.empty();
}

void assumeDefaults(NavigationMatch& match) {
    const auto& dataset = match.dataset.metadata;
    for (auto& value : match.chartedValues) {
        const bool clearance = value.kind == ChartedValueKind::verticalClearance;
        value.datum = clearance ? dataset.elevationDatum : dataset.depthDatum;
        value.units = clearance ? dataset.elevationUnits : dataset.depthUnits;
        value.uncertain = !value.value;
    }
}

void resolveMetadata(const Geos& geos, const FeatureStore& store, const std::vector<QueryPart>& parts,
    const NavigationQuery& query, std::span<NavigationMatch> matches, std::span<const std::size_t> order,
    NavigationQueryResult& result, std::stop_token stop) {
    const auto setValue = [](ChartedValue& value, const SpatialMetadata* first,
                             std::span<const NavigationMetadataRegion> regions, bool complete,
                             bool associationsComplete, bool inland) {
        const bool clearance = value.kind == ChartedValueKind::verticalClearance;
        const auto localDatum = [inland](const AttributeValue* datum) {
            return encodedObservationCode(datum, [inland](auto code) { return code == 24 || (inland && code >= 31); });
        };
        const auto datumCategory = clearance ? MetadataCategory::clearanceDatum : MetadataCategory::soundingDatum;
        const auto unitCategory = clearance ? MetadataCategory::clearanceUnits : MetadataCategory::depthUnits;
        const auto copyIfCommon = [&](MetadataCategory category) {
            const auto* encoded = first ? first->value(category) : nullptr;
            if (!encoded || !complete) return std::string{};
            const auto text = attributeText(*encoded);
            const auto* origin = category == datumCategory && localDatum(encoded)
                ? &first->find(category)->observations.front() : nullptr;
            for (const auto& region : regions) {
                const auto* candidate = region.metadata.value(category);
                if (!candidate || text != attributeText(*candidate)) return std::string{};
                if (origin) {
                    const auto& other = region.metadata.find(category)->observations.front();
                    if (region.metadata.generation != first->generation || other.method != origin->method ||
                        other.ordinal != origin->ordinal || other.record != origin->record) return std::string{};
                }
            }
            return text;
        };
        value.datum = copyIfCommon(datumCategory);
        value.units = copyIfCommon(unitCategory);
        const auto* datum = first ? first->find(datumCategory) : nullptr;
        value.datumIsDatasetDefault = datum && datum->usesDatasetDefault() && !value.datum.empty() &&
            std::ranges::all_of(regions, [&](const auto& region) {
                const auto* field = region.metadata.find(datumCategory);
                return field && field->usesDatasetDefault();
            });
        const auto doubtful = [](const SpatialMetadata& metadata) {
            const auto* quality = metadata.find(MetadataCategory::verticalMeasurementQuality);
            return quality && (quality->incomplete || encodedObservationCode(quality->value(),
                [](auto code) { return code == 2 || code == 3 || code == 4 || code == 5 || code == 7 || code == 9; }));
        };
        const bool uncertainDepth = value.kind == ChartedValueKind::reportedDepth ||
            value.kind == ChartedValueKind::clearanceAtUnknownLeastDepth ||
            (!clearance && ((first && doubtful(*first)) || std::ranges::any_of(regions, [&](const auto& region) {
                return doubtful(region.metadata);
            })));
        value.uncertain = value.kind == ChartedValueKind::unknownDepth || !value.value || value.datum.empty() ||
            value.units.empty() || uncertainDepth || !associationsComplete;
        // An Inland ENC reference level can be charted without a known relationship
        // to a live water level or a common vertical datum.
        if (inland && (clearance || localDatum(first ? first->value(datumCategory) : nullptr))) value.uncertain = true;
    };

    std::unique_ptr<SpatialMetadataResolver> resolver;
    // Even standalone queries without an engine budget must bound decoded
    // associations, including nodes fetched while reconstructing edges.
    std::optional<ResourceManager> localBudget;
    const StoredDatasetMetadata* last = nullptr;
    std::size_t processed{};
    for (const auto index : order) {
        if (stop.stop_requested()) return;
        if (++processed % 32 == 0) std::this_thread::yield();
        auto& match = matches[index];
        if (!match.dataset.recordCount) issue(result, NavigationQueryIssue::incompleteModel);
        if (!stop.stop_requested() && (query.metadata == NavigationMetadata::every || !match.chartedValues.empty())) {
            NavigationQueryResult own;
            auto& outcome = query.metadata == NavigationMetadata::every ? result : own;
            if (!last || last->version != match.dataset.version) {
                resolver.reset();
                resolver = std::make_unique<SpatialMetadataResolver>(store, match.dataset, combinedExtent(parts),
                    query.resources, stop);
                last = &match.dataset;
            }
            ResourceReservation associationWorkspace;
            MetadataAssociations associated;
            if (std::ranges::any_of(match.links, metadataAssociation)) {
                if (!query.resources && !localBudget)
                    localBudget.emplace(ResourceBudgets{.cpuBytes = 32U << 20, .temporaryBytes = 16U << 20});
                auto& budget = query.resources ? *query.resources : *localBudget;
                auto scratch = budget.tryReserve(ResourceKind::query, 2048, Priority::visibleChart);
                if (scratch) {
                    associated = metadataAssociations(geos, store, match, combinedExtent(parts), *scratch, outcome, stop);
                    // Keep the decoded associated records and GEOS primitives charged through resolution.
                    associationWorkspace = std::move(*scratch);
                } else {
                    associated.complete = false;
                    issue(outcome, NavigationQueryIssue::resourcePressure);
                }
            }
            auto metadata = MetadataQuery{&match.record, {}, {}, false, {}};
            const auto scalarDepth = std::ranges::find_if(match.chartedValues, [](const auto& observation) {
                return observation.kind == ChartedValueKind::depthContour || observation.kind == ChartedValueKind::leastDepth;
            });
            if (scalarDepth != match.chartedValues.end()) metadata.depth = scalarDepth->value;

            const bool soundingFeature = hasType(match.feature, {"SOUNDG", "Sounding"});
            const bool inland = isInlandEnc(match.dataset.metadata);
            bool geometryComplete = false;
            bool associationsComplete = associated.complete;
            if (!soundingFeature) {
                if (LocatedShape shape(geos, match.record.geometry); shape) {
                    geometryComplete = addGeometryMetadata(geos, parts, shape, *resolver, metadata, associated,
                        associationsComplete, query, match, outcome, stop);
                }
                if (!geometryComplete || !associationsComplete) issue(outcome, NavigationQueryIssue::incompleteAttributes);
            }

            std::size_t observations{};
            for (auto& value : match.chartedValues) {
                if (++observations % 128 == 0) {
                    if (stop.stop_requested()) return;
                    std::this_thread::yield();
                }
                if (soundingFeature && value.position) {
                    metadata.soundingCoordinate = true;
                    metadata.depth = value.value;
                    const OGRPoint point(value.position->longitude, value.position->latitude);
                    const bool selected = associated.select(geos, point, metadata);
                    auto resolved = resolver->at(*value.position, metadata);
                    resolved.incomplete |= !selected;
                    if (match.reservation.tryGrow(spatialMetadataBytes(resolved))) value.metadata = std::move(resolved);
                    else issue(outcome, NavigationQueryIssue::resourcePressure);
                    setValue(value, value.metadata ? &*value.metadata : nullptr, {}, value.metadata.has_value(),
                        selected, inland);
                } else {
                    const auto* first = match.metadataRegions.empty() ? nullptr : &match.metadataRegions.front().metadata;
                    setValue(value, first, match.metadataRegions, geometryComplete, associationsComplete, inland);
                }
            }
            if (resolver->resourcePressure()) issue(outcome, NavigationQueryIssue::resourcePressure);
            if (!own.issues.empty()) {
                issue(result, NavigationQueryIssue::incompleteAttributes);
                for (auto& value : match.chartedValues) value.uncertain = true;
            }
        }
        classify(query, match);
        if (std::ranges::any_of(match.chartedValues, [](const auto& value) {
                return value.uncertain || (value.kind == ChartedValueKind::depthAreaLimits && !value.upperValue);
            }) || std::ranges::any_of(match.links, [](const auto& link) {
                return link.resolution != LinkResolution::resolved;
            }) || hasType(match.feature, {"UNSARE", "UnsurveyedArea"})) {
            issue(result, NavigationQueryIssue::incompleteAttributes);
        }
    }
}

void applyMetadata(const Geos& geos, const FeatureStore& store, const std::vector<QueryPart>& parts,
    const NavigationQuery& query, NavigationQueryResult& result, std::stop_token stop, unsigned workers) {
    std::vector<std::size_t> order(result.matches.size());
    std::iota(order.begin(), order.end(), 0);
    const auto versionOrder = [&](std::size_t index) {
        const auto& version = result.matches[index].dataset.version;
        return std::tie(version.source, version.member, version.fingerprint);
    };
    std::ranges::sort(order, {}, versionOrder);

    // Keep a resolver and its spatial index together for a whole dataset.
    // A short page or a large number of corridor sections cannot amortize
    // constructing private GEOS predicates. Shared resource admission must
    // stay ordered, as must all callbacks during the SQLite candidate scan.
    workers = std::min<std::size_t>(workers, order.size() / std::max<std::size_t>(32, parts.size()));
    if (workers < 2 || query.resources || query.metadata == NavigationMetadata::every ||
        query.kind != NavigationQueryKind::corridor || versionOrder(order.front()) == versionOrder(order.back())) {
        resolveMetadata(geos, store, parts, query, result.matches, order, result, stop);
        return;
    }

    std::vector<std::span<const std::size_t>> groups;
    for (std::size_t i = 0; i < order.size();) {
        auto end = i + 1;
        while (end < order.size() && versionOrder(order[i]) == versionOrder(order[end])) ++end;
        groups.emplace_back(order.data() + i, end - i);
        i = end;
    }
    // Workers write disjoint matches. Merge diagnostics in the original
    // version order, regardless of which shard finishes first.
    std::vector<NavigationQueryResult> diagnostics(groups.size());
    std::atomic<std::size_t> next{};
    runWorkers(std::min<std::size_t>(workers, groups.size()), [&, mounts = currentPacks()] {
        const PackScope scope(mounts);
        const Geos local;
        ResourceReservation working;
        const auto sections = queryParts(local, query, working, stop);
        while (!stop.stop_requested()) {
            const auto i = next.fetch_add(1, std::memory_order_relaxed);
            if (i >= groups.size()) break;
            resolveMetadata(local, store, sections, query, result.matches, groups[i], diagnostics[i], stop);
            std::this_thread::yield();
        }
    });
    for (const auto& group : diagnostics)
        for (const auto problem : group.issues) issue(result, problem);
}

auto nearestRank(const std::optional<double>& distance, const FeatureSearchResult& feature) {
    return std::tie(distance, feature.source, feature.member, feature.sourceId);
}

bool closer(const NavigationMatch& a, const NavigationMatch& b) {
    return nearestRank(a.distanceMetres, a.feature) < nearestRank(b.distanceMetres, b.feature);
}

} // namespace

std::vector<ChartedValue> chartedValues(const FeatureSearchResult& feature, const ChartFeature& record) {
    std::vector<ChartedValue> values;
    if (modeled(record)) return values;
    const auto append = [&](ChartedValueKind kind, std::optional<double> value, std::optional<double> upper,
                            std::string source) {
        values.push_back({kind, value, upper, {}, {}, {}, std::move(source), false, true, {}});
    };
    if (hasType(feature, {"SOUNDG", "Sounding"})) {
        append(ChartedValueKind::unknownDepth, {}, {}, "Z");
    } else if (hasType(feature, {"DEPARE", "DepthArea", "DRGARE", "DredgedArea"})) {
        const auto* lower = chartAttribute(record, {"DRVAL1", "depthRangeMinimumValue"});
        const auto* upper = chartAttribute(record, {"DRVAL2", "depthRangeMaximumValue"});
        append(ChartedValueKind::depthAreaLimits, chartNumber(lower), chartNumber(upper), lower ? lower->code : "DRVAL1");
    } else if (hasType(feature, {"DEPCNT", "DepthContour"})) {
        const auto* source = chartAttribute(record, {"VALDCO", "valueOfDepthContour"});
        append(ChartedValueKind::depthContour, chartNumber(source), {}, source ? source->code : "VALDCO");
    } else if (bathymetricDanger(feature)) {
        const auto* source = chartAttribute(record, {"VALSOU", "valueOfSounding"});
        const auto* quality = chartAttribute(record, {"QUASOU", "qualityOfVerticalMeasurement"});
        const auto depth = chartNumber(source);
        auto kind = ChartedValueKind::unknownDepth;
        switch (chartedHazardDepthKind(depth, quality ? &quality->value() : nullptr)) {
        case ChartedHazardDepth::leastDepth: kind = ChartedValueKind::leastDepth; break;
        case ChartedHazardDepth::clearance: kind = ChartedValueKind::clearanceAtUnknownLeastDepth; break;
        case ChartedHazardDepth::reported: kind = ChartedValueKind::reportedDepth; break;
        case ChartedHazardDepth::unknown: break;
        }
        append(kind, depth, {}, source ? source->code : "VALSOU");
    }
    for (const auto& codes : {
        std::pair{"VERCLR", "verticalClearanceFixed.verticalClearanceValue"},
        std::pair{"VERCOP", "verticalClearanceOpen.verticalClearanceValue"},
        std::pair{"VERCCL", "verticalClearanceClosed.verticalClearanceValue"},
        std::pair{"VERCSA", "verticalClearanceSafe.verticalClearanceValue"}}) {
        if (const auto* source = chartAttribute(record, {codes.first, codes.second})) {
            append(ChartedValueKind::verticalClearance, chartNumber(source), {}, source->code);
        }
    }
    if (values.empty() && hasType(feature, {"BRIDGE", "Bridge", "SpanFixed", "SpanOpening",
        "CBLOHD", "CableOverhead", "PIPOHD", "PipelineOverhead"})) {
        append(ChartedValueKind::verticalClearance, {}, {}, {});
    }
    return values;
}

bool fitsCorridorBudget(std::span<const GeoPoint> points) {
    if (points.size() > maximumSections + 1) return false;
    std::size_t sections{};
    for (std::size_t i = 1; i < points.size(); ++i) {
        const auto leg = geodesicInverse(points[i-1], points[i]);
        if (!std::isfinite(leg.distanceMetres)) return false;
        sections += std::max(1u, static_cast<unsigned>(std::ceil(leg.distanceMetres / corridorSectionMetres)));
        if (sections > maximumSections) return false;
    }
    return true;
}

namespace {
// Adjoining charts can divide a common edge at different vertices. The two
// projected edges then differ by up to twice the metric edge tolerance.
constexpr double seamMetres = 0.25;
} // namespace

struct CorridorSections::State {
    struct Section {
        QueryPart part;
        std::size_t leg;
        std::map<std::size_t, GeosShape> detail, unresolved;
    };
    Geos geos;
    ResourceReservation working;
    std::vector<Section> sections;
    std::stop_token stop;
    std::vector<ChartDetail> charts;
    std::map<const std::uint8_t*, LocatedShape> shapes;

    // Only for geometry that the caller retains with the chart detail.
    LocatedShape& located(std::span<const std::uint8_t> wkb) {
        auto it = shapes.find(wkb.data());
        if (it == shapes.end()) it = shapes.emplace(wkb.data(), LocatedShape(geos, wkb)).first;
        return it->second;
    }

    // Null for a geometry that cannot be projected, or an invalid one if the
    // caller needs its topology.
    GeosShape local(const Section& section, LocatedShape& source, bool topology = false) const {
        auto copies = projectedCopies(geos, section.part, source, nullptr, stop);
        if (copies.incomplete || copies.geometry.size() != 1 ||
            (topology && !copies.valid(geos, copies.geometry.front()))) return geos.own(nullptr);
        return std::move(copies.geometry.front());
    }

    // Whether a part of the section leaves out less than a gap that counts. A
    // seam is thinner than seamMetres, so nothing smaller than a disc of that
    // width can hold a gap.
    bool fills(const Section& section, const GEOSGeometry* part) const {
        double whole{}, area{};
        return GEOSArea_r(geos, section.part.predicate.get(), &whole) && GEOSArea_r(geos, part, &area) &&
            whole - area < seamMetres * seamMetres / 2;
    }

    // Both lie within the section. Null if either is.
    GeosShape meet(const Section& section, GeosShape a, GeosShape b) const {
        if (!a || !b || fills(section, b.get())) return b ? std::move(a) : std::move(b);
        if (fills(section, a.get())) return b;
        return geos.own(GEOSIntersection_r(geos, a.get(), b.get()));
    }

    // Union of the polygons within one section, or null on failure.
    GeosShape dissolve(const Section& section, std::span<const std::span<const std::uint8_t>> polygons) {
        std::vector<GeosShape> parts;
        for (const auto wkb : polygons) {
            auto& source = located(wkb);
            if (stop.stop_requested() || source.dimension() != 2) return geos.own(nullptr);
            if (!overlaps(section.part.extent, source.extent)) continue;
            const auto shape = local(section, source, true);
            if (!shape) return geos.own(nullptr);
            auto clipped = geos.own(GEOSIntersection_r(geos, section.part.predicate.get(), shape.get()));
            // A piece that covers the whole section is the union with all others.
            // Avoid overlaying hundreds of nested depth polygons in that case.
            if (!clipped || fills(section, clipped.get())) return clipped;
            if (GEOSisEmpty_r(geos, clipped.get()) != 1) parts.push_back(std::move(clipped));
        }
        std::vector<GEOSGeometry*> members;
        for (auto& part : parts) members.push_back(part.release());
        // The collection owns its members, also when it cannot be created.
        const auto collection = geos.own(GEOSGeom_createCollection_r(geos, GEOS_GEOMETRYCOLLECTION, members.data(),
                                                                     static_cast<unsigned>(members.size())));
        return collection ? geos.own(GEOSUnaryUnion_r(geos, collection.get())) : geos.own(nullptr);
    }

    GeosShape covered(const Section& section, const CorridorEvidence& cell, bool depth) {
        auto available = dissolve(section, cell.coverage);
        if (available && !cell.exclusions.empty()) {
            const auto removed = dissolve(section, cell.exclusions);
            available = geos.own(removed ? GEOSDifference_r(geos, available.get(), removed.get()) : nullptr);
        }
        if (available && depth && GEOSisEmpty_r(geos, available.get()) != 1)
            available = meet(section, std::move(available), dissolve(section, cell.depths));
        return available;
    }

    // An unusable polygon cannot supply detail. Its chart then replaces nothing.
    const GEOSGeometry* detail(Section& section, std::size_t chart) {
        if (auto it = section.detail.find(chart); it != section.detail.end()) return it->second.get();
        const auto& source = charts[chart];
        auto shape = covered(section, source.evidence, true);
        if (shape && GEOSisEmpty_r(geos, shape.get()) != 1)
            shape = meet(section, std::move(shape), dissolve(section, source.quality));
        if (shape && GEOSisEmpty_r(geos, shape.get()) == 1) shape.reset();
        return section.detail.emplace(chart, std::move(shape)).first->second.get();
    }

    // The part of the section that no larger scale chart describes.
    const GEOSGeometry* unresolved(Section& section, std::size_t chart) {
        if (auto it = section.unresolved.find(chart); it != section.unresolved.end()) return it->second.get();
        auto rest = geos.own(GEOSGeom_clone_r(geos, section.part.predicate.get()));
        for (const auto finer : charts[chart].finer) {
            const auto* mask = detail(section, finer);
            if (!mask) continue;
            if (fills(section, mask)) {
                rest = geos.own(GEOSGeom_createEmptyPolygon_r(geos));
                break;
            }
            const auto joined = geos.own(GEOSBuffer_r(geos, mask, seamMetres, 2));
            auto next = joined ? geos.own(GEOSDifference_r(geos, rest.get(), joined.get())) : geos.own(nullptr);
            if (!next) throw std::runtime_error("Cannot subtract chart detail");
            rest = std::move(next);
            if (GEOSisEmpty_r(geos, rest.get()) == 1) break;
        }
        return section.unresolved.emplace(chart, std::move(rest)).first->second.get();
    }

    bool touches(const GEOSGeometry* area, const GEOSGeometry* shape) const {
        const auto match = GEOSIntersects_r(geos, area, shape);
        if (match == 2) throw std::runtime_error("Cannot intersect leg evidence");
        return match == 1;
    }
};

CorridorSections::CorridorSections(const NavigationQuery& query, std::stop_token stop) : state(std::make_unique<State>()) {
    validate(query);
    if (query.kind != NavigationQueryKind::corridor) throw std::invalid_argument("Expected a corridor query");
    state->stop = stop;
    NavigationQuery leg;
    leg.kind = NavigationQueryKind::corridor;
    leg.radiusMetres = query.radiusMetres;
    for (std::size_t i = 1; i < query.points.size() && !stop.stop_requested(); ++i) {
        leg.points = {query.points[i - 1], query.points[i]};
        if (!query.segmentRadii.empty()) leg.radiusMetres = query.segmentRadii.at(i - 1);
        for (auto& part : queryParts(state->geos, leg, state->working, stop))
            state->sections.push_back({std::move(part), i - 1, {}, {}});
        if (state->sections.size() > maximumSections) throw std::invalid_argument("Route exceeds the query section limit");
    }
}
CorridorSections::~CorridorSections() = default;

std::vector<std::size_t> CorridorSections::legs(std::span<const std::uint8_t> wkb) const {
    std::vector<std::size_t> result;
    LocatedShape source(state->geos, wkb);
    if (!source) return result;
    for (const auto& section : state->sections) {
        if (state->stop.stop_requested()) break;
        if ((!result.empty() && result.back() == section.leg) || !overlaps(section.part.extent, source.extent)) continue;
        const auto shape = state->local(section, source);
        if (!shape) throw std::runtime_error("Incomplete leg evidence projection");
        if (state->touches(section.part.predicate.get(), shape.get())) result.push_back(section.leg);
    }
    return result;
}

std::optional<GeoPoint> CorridorSections::contact(std::span<const std::uint8_t> wkb) const {
    LocatedShape source(state->geos, wkb);
    if (!source) return {};
    for (const auto& section : state->sections) {
        if (state->stop.stop_requested()) break;
        if (!overlaps(section.part.extent, source.extent)) continue;
        const auto shape = state->local(section, source);
        if (!shape) throw std::runtime_error("Incomplete leg evidence projection");
        if (!state->touches(section.part.predicate.get(), shape.get())) continue;
        const auto [a, b] = section.part.axis;
        const auto along = [&](double share) { return Point{std::lerp(a.x, b.x, share), std::lerp(a.y, b.y, share)}; };
        const double length = std::hypot(b.x - a.x, b.y - a.y);
        double lo = 0, hi = 1;
        for (int n = 0; n < 20 && (hi - lo) * length > 1; ++n) {
            const double middle = (lo + hi) / 2;
            const auto end = along(middle);
            OGRLineString line;
            line.addPoint(a.x, a.y);
            line.addPoint(end.x, end.y);
            const auto axis = state->geos.read(line);
            double metres{};
            if (!axis || !GEOSDistance_r(state->geos, axis.get(), shape.get(), &metres)) break;
            (metres > section.part.radius ? lo : hi) = middle;
        }
        return section.part.projection.inverse(along(hi));
    }
    return {};
}

bool CorridorSections::covers(std::span<const CorridorEvidence> areas, bool requireDepth,
                              std::vector<GeoPoint>* gaps) const {
    if (areas.empty() || state->sections.empty()) return false;
    const auto& geos = state->geos;
    state->shapes.clear();
    for (const auto& section : state->sections) {
        auto remaining = geos.own(GEOSGeom_clone_r(geos, section.part.predicate.get()));
        for (const auto& cell : areas) {
            if (state->stop.stop_requested() || !remaining) return false;
            if (cell.coverage.empty() || (requireDepth && cell.depths.empty())) continue;
            const auto available = state->covered(section, cell, requireDepth);
            if (!available) return false;
            if (GEOSisEmpty_r(geos, available.get()) == 1) continue;
            if (state->fills(section, available.get())) {
                remaining = geos.own(GEOSGeom_createEmptyPolygon_r(geos));
                break;
            }
            remaining = geos.own(GEOSDifference_r(geos, remaining.get(), available.get()));
            if (!remaining) return false;
            if (GEOSisEmpty_r(geos, remaining.get()) == 1) break;
        }
        if (GEOSisEmpty_r(geos, remaining.get()) == 1) continue;
        // A seam between adjoining charts leaves slivers. A gap has a width.
        const auto gap = geos.own(GEOSBuffer_r(geos, remaining.get(), -seamMetres / 2, 2));
        if (gap && GEOSisEmpty_r(geos, gap.get()) == 1) continue;
        if (!gap || !gaps) return false;
        const auto inside = geos.own(GEOSPointOnSurface_r(geos, gap.get()));
        Point at;
        if (!inside || GEOSGeomGetX_r(geos, inside.get(), &at.x) != 1 || GEOSGeomGetY_r(geos, inside.get(), &at.y) != 1)
            return false;
        gaps->push_back(section.part.projection.inverse(at));
    }
    state->shapes.clear();
    return !state->stop.stop_requested() && (!gaps || gaps->empty());
}

void CorridorSections::setDetail(std::vector<ChartDetail> charts) {
    state->shapes.clear();
    for (auto& section : state->sections) {
        section.detail.clear();
        section.unresolved.clear();
    }
    state->charts = std::move(charts);
}

std::vector<std::size_t> CorridorSections::replacedBy(std::size_t chart, std::span<const std::uint8_t> wkb) const {
    std::vector<std::size_t> result;
    const auto& finer = state->charts.at(chart).finer;
    LocatedShape source(state->geos, wkb);
    if (finer.empty() || !source) return result;
    for (auto& section : state->sections) {
        if (state->stop.stop_requested()) return {};
        if (!overlaps(section.part.extent, source.extent)) continue;
        const auto shape = state->local(section, source, true);
        if (!shape || state->touches(state->unresolved(section, chart), shape.get())) return {};
        for (const auto other : finer)
            if (std::ranges::find(result, other) == result.end())
                if (const auto* mask = state->detail(section, other); mask && state->touches(mask, shape.get()))
                    result.push_back(other);
    }
    return result;
}

bool coversCorridor(const NavigationQuery& query, std::span<const CorridorEvidence> areas, bool requireDepth,
                    std::stop_token stop) {
    return query.kind == NavigationQueryKind::corridor && CorridorSections(query, stop).covers(areas, requireDepth);
}

std::optional<double> separation(std::span<const std::uint8_t> first, std::span<const std::uint8_t> second) {
    const auto a = parseShape(first), b = parseShape(second);
    if (!a || !b) return {};
    OGREnvelope bounds;
    a->getEnvelope(&bounds);
    const Geos geos;
    std::vector<QueryPart> parts;
    addMetricPart(geos, parts, {std::midpoint(bounds.MinX, bounds.MaxX), std::midpoint(bounds.MinY, bounds.MaxY)},
                  {}, {}, 0, 1, true);
    const auto x = projected(geos, parts.front(), *a), y = projected(geos, parts.front(), *b);
    double metres{};
    if (!x || !y || !GEOSDistance_r(geos, x.get(), y.get(), &metres)) return {};
    return metres;
}

bool clearsSpanEnds(const NavigationQuery& query, std::span<const std::uint8_t> wkb,
                     double width, std::stop_token stop) {
    const auto shape = parseShape(wkb);
    if (!shape || wkbFlatten(shape->getGeometryType()) != wkbLineString) return false;
    auto line = shape->toLineString();
    if (line->getNumPoints() != 2) return false;
    const GeoPoint a{line->getX(0),line->getY(0)}, b{line->getX(1),line->getY(1)};
    const auto length = geodesicInverse(a,b).distanceMetres;
    // A narrower unspecified opening could be anywhere on the deck.
    if (!(length > 2*query.radiusMetres && width >= length)) return false;
    const Geos geos;
    ResourceReservation working;
    for (const auto& part : queryParts(geos, query, working, stop)) {
        for (auto end : {a,b}) {
            auto point = projected(geos,part,OGRPoint(end.longitude,end.latitude));
            if (!point || GEOSDisjoint_r(geos,part.predicate.get(),point.get()) != 1) return false;
        }
    }
    return !stop.stop_requested();
}

bool visitOutlines(const FeatureStore& store, FeatureQueryExtent extent,
                   const std::function<void(const NavigationMatch&)>& visitor, std::stop_token stop,
                   unsigned workers, const FeatureStore::RecordFilter& wanted) {
    // Depths and coverage lines add nothing to the areas that they bound.
    static const auto classes = [] {
        std::vector<std::string_view> result;
        FeatureSearchResult f;
        for (const auto name : routingClasses) {
            f.type = name;
            if (!hasType(f, {"SOUNDG", "Sounding", "DEPCNT", "DepthContour", "COALNE", "Coastline", "SBDARE",
                             "SeabedArea", "M_ACCY", "QualityOfSurvey", "QualityOfNonBathymetricData", "M_SDAT",
                             "SoundingDatum", "M_VDAT", "VerticalDatum", "M_COVR", "DataCoverage"}))
                result.push_back(name);
        }
        return result;
    }();
    const NavigationQuery query;
    const Geos geos;
    const auto visit = [&](const StoredDatasetMetadata& dataset, const ChartFeature& record) {
        const auto& version = dataset.version;
        NavigationMatch match{{version.source, version.member, dataset.metadata.cell, record.sourceId, record.type.text(),
                               record.sourceType.text(), {}, {}, version.fingerprint}, dataset, record, {}, {}, {}, {}, {}, {}, {}};
        observations(geos, {}, OGRPoint(), match);
        assumeDefaults(match);
        classify(query, match);
        visitor(match);
        return !stop.stop_requested();
    };
    const auto read = [&](FeatureQueryExtent box) {
        return store.visitPlanningFeatures(box, classes, 1'000'000, visit, stop, workers, wanted);
    };
    if (extent.west <= extent.east) return read(extent);
    return read({extent.west, extent.south, 180, extent.north}) && read({-180, extent.south, extent.east, extent.north});
}

NavigationQueryResult queryNavigation(const FeatureStore& store, const NavigationQuery& query, std::stop_token stop,
                                      unsigned workers) {
    validate(query);
    NavigationQueryResult result;
    if (stop.stop_requested()) {
        issue(result, NavigationQueryIssue::cancelled);
        return result;
    }
    if (query.cursor && query.cursor->navigationScope != navigationScope(query)) {
        issue(result, NavigationQueryIssue::cursorScopeMismatch);
        return result;
    }
    ResourceReservation working;
    if (query.resources) {
        const auto estimate = (64U << 10) + query.points.size() * 128;
        auto reserved = query.resources->tryReserve(ResourceKind::query, estimate, Priority::visibleChart);
        if (!reserved) {
            issue(result, NavigationQueryIssue::resourcePressure);
            return result;
        }
        working = std::move(*reserved);
    }
    const Geos geos;
    std::vector<QueryPart> parts;
    try {
        parts = queryParts(geos, query, working, stop);
    } catch (const ResourcePressure&) {
        issue(result, NavigationQueryIssue::resourcePressure);
        return result;
    }
    if (stop.stop_requested()) {
        issue(result, NavigationQueryIssue::cancelled);
        return result;
    }
    const auto reserve = [&](std::size_t bytes) -> std::optional<ResourceReservation> {
        if (!query.resources) return ResourceReservation{};
        auto reservation = query.resources->tryReserve(ResourceKind::query, bytes, Priority::visibleChart);
        if (!reservation) issue(result, NavigationQueryIssue::resourcePressure);
        return reservation;
    };
    // GEOS and OGR geometry, WKB, transient SQLite values and overlay
    // topology can coexist while a predicate runs. WKB size is a lower
    // bound for those allocations and the estimate includes that overlap.
    const auto candidateMemory = [&](const IndexedFeature& candidate) {
        return reserve(candidate.geometry.size() * 16 + (16U << 10));
    };
    const auto nearest = query.kind == NavigationQueryKind::nearest;
    const bool needCoverage = query.subset == NavigationSubset::full ||
        query.subset == NavigationSubset::coverage || query.subset == NavigationSubset::areas ||
        query.subset == NavigationSubset::waterPath;
    std::vector<FeatureQueryExtent> windows;
    for (const auto& part : parts) windows.insert(windows.end(), part.windows.begin(), part.windows.end());
    if (windows.size() == 1) windows.clear();
    const auto scan = store.visitSpatialCandidates(combinedExtent(parts), query.featureClass, query.cursor,
        query.candidateLimit, [&](const auto& candidate) {
            if (!needCoverage) return;
            const auto memory = candidateMemory(candidate);
            if (memory) addCoverage(geos, parts, candidate, result, working, query.resources.get(), stop);
            else issue(result, NavigationQueryIssue::uncertainCoverage);
        }, [&](const IndexedFeature& candidate) {
            if (!relevant(candidate.summary, query.subset)) return true;
            const auto memory = candidateMemory(candidate);
            if (!memory) return false;
            const auto& summary = candidate.summary;
            // An object of no other concern to a route can still have a rule.
            // Look for one before the geometry.
            if (query.kind == NavigationQueryKind::corridor && query.featureClass.empty() && !routeRelevant(summary)) {
                if (summary.extent && std::ranges::none_of(parts, [&](const auto& part) {
                        return overlaps(part.extent, *summary.extent);
                    })) return true;
                if (!chartAttribute(candidate.attributes(), {"RESTRN", "restriction", "restrn", "inlandRestrictionCode",
                                                             "WATLEV", "waterLevelEffect"})) return true;
            }
            LocatedShape shape(geos, candidate.geometry);
            // Without an extent, a position of the object is not on the globe.
            if (!shape || !summary.extent) {
                issue(result, NavigationQueryIssue::invalidGeometry);
                return true;
            }
            auto distance = std::optional<double>{};
            auto position = std::optional<GeoPoint>{};
            bool matched = false;
            for (const auto& part : parts) {
                if (stop.stop_requested()) return false;
                if (summary.extent && !overlaps(part.extent, *summary.extent)) continue;
                const auto projected = checkProjection(geos, part, shape, query.resources.get(), result, stop);
                if (stop.stop_requested()) return false;
                for (const auto& geometry : projected.geometry) {
                    if (!projected.valid(geos, geometry)) {
                        issue(result, NavigationQueryIssue::invalidGeometry);
                        continue;
                    }
                    if (nearest) {
                        const auto origin = geos.own(GEOSGeom_createPointFromXY_r(geos, 0, 0));
                        double metres{}, x{}, y{};
                        if (!origin || !GEOSDistance_r(geos, origin.get(), geometry.get(), &metres)) {
                            issue(result, NavigationQueryIssue::invalidGeometry);
                            continue;
                        }
                        if (metres > query.radiusMetres) continue;
                        auto* points = GEOSNearestPoints_r(geos, origin.get(), geometry.get());
                        if (points && GEOSCoordSeq_getXY_r(geos, points, 1, &x, &y)) {
                            position = part.projection.inverse({x, y});
                        }
                        if (points) GEOSCoordSeq_destroy_r(geos, points);
                        if (!position) {
                            issue(result, NavigationQueryIssue::invalidGeometry);
                            continue;
                        }
                        distance = metres;
                        matched = true;
                        break;
                    }
                    const auto intersection = GEOSIntersects_r(geos, part.predicate.get(), geometry.get());
                    if (intersection == 1) {
                        matched = true;
                        break;
                    }
                    if (intersection == 2) issue(result, NavigationQueryIssue::invalidGeometry);
                }
                if (matched) break;
            }
            if (!matched) return true;
            if (!nearest && result.matches.size() == query.limit) {
                issue(result, NavigationQueryIssue::resultLimit);
                return false;
            }
            const bool replaceNearest = nearest && result.matches.size() == query.limit;
            if (replaceNearest) {
                issue(result, NavigationQueryIssue::resultLimit);
                const auto& worst = result.matches.front();
                if (nearestRank(distance, summary) >= nearestRank(worst.distanceMetres, worst.feature)) return true;
            }
            auto details = candidate.details();
            const auto typedRecords = details.record.attributes.size() + details.record.sourceAttributes.size() +
                details.dataset.metadata.sourceAttributes.size() + details.links.size();
            auto retained = reserve(candidate.geometry.size() * 2 + typedRecords * 256 + (4U << 10));
            if (!retained) return false;
            NavigationMatch match{summary, std::move(details.dataset), std::move(details.record),
                                  std::move(details.links), {}, {}, position, distance, std::move(*retained), {}};
            if (const auto* geometry = shape.geometry()) observations(geos, parts, *geometry, match);
            if (!nearest) {
                result.matches.push_back(std::move(match));
                return true;
            }
            if (replaceNearest) {
                std::ranges::pop_heap(result.matches, closer);
                result.matches.pop_back();
            }
            result.matches.push_back(std::move(match));
            std::ranges::push_heap(result.matches, closer);
            return true;
        }, stop, windows);
    if (scan.cancelled || stop.stop_requested()) issue(result, NavigationQueryIssue::cancelled);
    if (scan.candidateLimit) issue(result, NavigationQueryIssue::candidateLimit);
    if (scan.coverageCandidateLimit) issue(result, NavigationQueryIssue::coverageCandidateLimit);
    if (scan.catalogueChanged) issue(result, NavigationQueryIssue::catalogueChanged);
    if (scan.cursorScopeMismatch) issue(result, NavigationQueryIssue::cursorScopeMismatch);
    if (nearest) std::ranges::sort_heap(result.matches, closer);
    else if (scan.next) {
        result.next = scan.next;
        result.next->navigationScope = query.cursor ? query.cursor->navigationScope : navigationScope(query);
    }
    if (query.subset == NavigationSubset::full || query.subset == NavigationSubset::areas || query.subset == NavigationSubset::nearbyDepth)
        applyMetadata(geos, store, parts, query, result, stop, workers);
    bool haveDepth = false, missingDepth = false;
    for (const auto& match : result.matches) {
        for (const auto& observation : match.chartedValues) {
            if (observation.kind == ChartedValueKind::verticalClearance) continue;
            haveDepth |= observation.kind != ChartedValueKind::unknownDepth && observation.value.has_value();
            missingDepth |= observation.uncertain ||
                (observation.kind == ChartedValueKind::depthAreaLimits && !observation.upperValue);
        }
    }
    if (haveDepth) result.depth = missingDepth ? NavigationDepthStatus::incomplete : NavigationDepthStatus::chartedValues;
    if (scan.coverageCandidateLimit || scan.catalogueChanged || scan.cursorScopeMismatch || scan.cancelled) {
        issue(result, NavigationQueryIssue::uncertainCoverage);
    }
    if (needCoverage && !scan.catalogueChanged && !scan.cursorScopeMismatch && !scan.cancelled && !stop.stop_requested()) {
        finishCoverage(geos, parts, result, stop);
    }
    if (stop.stop_requested()) {
        issue(result, NavigationQueryIssue::cancelled);
        result.next.reset();
        result.coverage = NavigationCoverageStatus::unknown;
    }
    return result;
}

std::future<NavigationQueryResult> queryNavigationAsync(
    std::shared_ptr<const FeatureStore> store, NavigationQuery query, std::stop_token stop) {
    if (!store) throw std::invalid_argument("Navigation query requires a feature store");
    const auto immediate = [](NavigationQueryIssue reason) {
        NavigationQueryResult result;
        issue(result, reason);
        std::promise<NavigationQueryResult> complete;
        complete.set_value(std::move(result));
        return complete.get_future();
    };
    if (stop.stop_requested()) return immediate(NavigationQueryIssue::cancelled);
    struct Executor {
        Scheduler scheduler{1};
        std::jthread worker{[this](std::stop_token token) { scheduler.work(token); }};
        ~Executor() { scheduler.close(); }
    };
    static Executor executor;
    auto job = std::make_shared<std::packaged_task<NavigationQueryResult()>>(
        [store = std::move(store), query = std::move(query), stop] {
            return queryNavigation(*store, query, stop);
        });
    try {
        executor.scheduler.post(Priority::visibleChart, [job] { (*job)(); });
    } catch (const std::runtime_error&) {
        return immediate(NavigationQueryIssue::queryQueueUnavailable);
    }
    return job->get_future();
}

} // namespace chart
