/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "relief/relief_coast.hpp"

#include <geos_c.h>
#include <ogr_geometry.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <map>
#include <span>
#include <stdexcept>
#include <vector>

namespace chart {
namespace {

struct Context {
    GEOSContextHandle_t handle{GEOS_init_r()};

    Context() {
        if (!handle) throw std::runtime_error("Cannot initialize ENC coastal geometry");
    }
    ~Context() { GEOS_finish_r(handle); }
    Context(const Context&) = delete;
    Context& operator=(const Context&) = delete;
};

struct GeometryDeleter {
    GEOSContextHandle_t context{};

    void operator()(GEOSGeometry* shape) const { GEOSGeom_destroy_r(context, shape); }
};

using Geometry = std::unique_ptr<GEOSGeometry, GeometryDeleter>;

struct PreparedDeleter {
    GEOSContextHandle_t context{};

    void operator()(const GEOSPreparedGeometry* shape) const { GEOSPreparedGeom_destroy_r(context, shape); }
};

using Prepared = std::unique_ptr<const GEOSPreparedGeometry, PreparedDeleter>;

struct Area {
    Geometry geometry;
    Prepared prepared;
    Bounds bounds;
};

struct SurfaceClaim {
    Area area;
    ReliefMaterial material;
};

constexpr int coastalBlockSide = 8;
constexpr int denseCoastCoordinates = 1024;
constexpr double coastalGridMargin = 0.00001;

struct CoastalBlock {
    std::array<Area, 2> areas;
    bool dense{};
};

class TranslateToTile : public OGRDefaultGeometryVisitor {
public:
    explicit TranslateToTile(Point offset) : offset_(offset) {}

    void visit(OGRPoint* point) override {
        point->setX(point->getX() + offset_.x);
        point->setY(point->getY() + offset_.y);
    }

private:
    Point offset_;
};

std::array<Point, 4> corners(Bounds bounds) {
    return {{{bounds.west, bounds.south}, {bounds.east, bounds.south},
             {bounds.east, bounds.north}, {bounds.west, bounds.north}}};
}

double signedArea(std::array<Point, 3> points) {
    const auto [a, b, c] = points;
    return (b.x - a.x) * (c.y - a.y) - (c.x - a.x) * (b.y - a.y);
}

// The charted shoreline's segments, bucketed on a uniform grid, for exact
// distances within a short range.
class SegmentIndex {
public:
    void build(std::vector<std::array<Point, 2>> segments, Bounds extent) {
        segments_ = std::move(segments);
        extent_ = extent;
        // About one cell per segment along each axis of a square grid, so
        // that a detailed shoreline spreads over many cells. A segment is
        // listed in the cells it passes through, not its bounding box; a
        // grid whose lists would exceed the budget is made coarser, down to
        // 16 x 16. Past that there are no lists, and a query scans every
        // segment.
        constexpr int minSide = 16, maxSide = 1024;
        constexpr std::size_t maxEntries = std::size_t{16} << 20;
        scanAll_ = false;
        int side = std::clamp(static_cast<int>(std::sqrt(static_cast<double>(segments_.size()))), minSide, maxSide);
        for (;; side = side > minSide ? std::max(minSide, side / 2) : 0) {
            if (side == 0) {
                scanAll_ = true;
                start_.clear();
                items_.clear();
                return;
            }
            const double span = std::max({extent.east - extent.west, extent.north - extent.south, 1e-9});
            cell_ = span / side;
            columns_ = std::clamp(static_cast<int>(std::ceil((extent.east - extent.west) / cell_)), 1, side);
            rows_ = std::clamp(static_cast<int>(std::ceil((extent.north - extent.south) / cell_)), 1, side);
            // Compressed rows: count, then fill each cell's list of segments.
            // Counting stops once the budget is passed, so it cannot wrap.
            start_.assign(static_cast<std::size_t>(columns_) * rows_ + 1, 0);
            std::size_t entries = 0;
            for (const auto& segment : segments_) {
                visit(segment, [&](std::size_t cell) { ++start_[cell + 1]; ++entries; });
                if (entries > maxEntries) break;
            }
            if (entries > maxEntries) continue;
            for (std::size_t i = 1; i < start_.size(); ++i) start_[i] += start_[i - 1];
            break;
        }
        items_.resize(start_.back());
        auto next = start_;
        for (std::uint32_t i = 0; i < segments_.size(); ++i) {
            visit(segments_[i], [&](std::size_t cell) { items_[next[cell]++] = i; });
        }
    }

    // The distance to the nearest segment, or limit when none is closer.
    // Rings of cells around the point's cell are searched outward until no
    // closer segment can lie beyond them.
    [[nodiscard]] double distance(Point point, double limit) const {
        if (segments_.empty()) return limit;
        if (scanAll_) {
            double best = limit;
            for (const auto& segment : segments_) best = std::min(best, segmentDistance(point, segment));
            return best;
        }
        const auto [c0, c1] = range(point.x - limit, point.x + limit, extent_.west, columns_);
        const auto [r0, r1] = range(point.y - limit, point.y + limit, extent_.south, rows_);
        double best = limit;
        const auto scan = [&](int r, int first, int last) {
            const auto row = static_cast<std::size_t>(r) * columns_;
            for (auto i = start_[row + first]; i < start_[row + last + 1]; ++i) {
                best = std::min(best, segmentDistance(point, segments_[items_[i]]));
            }
        };
        const bool inside = point.x >= extent_.west && point.x <= extent_.east &&
                            point.y >= extent_.south && point.y <= extent_.north;
        if (!inside) {
            for (int r = r0; r <= r1; ++r) scan(r, c0, c1);
            return best;
        }
        const int column = range(point.x, point.x, extent_.west, columns_).first;
        const int row = range(point.y, point.y, extent_.south, rows_).first;
        // Every point of a cell in ring k lies at least (k - 1) cells away.
        for (int k = 0; (k - 1) * cell_ < best; ++k) {
            if (column - k < c0 && column + k > c1 && row - k < r0 && row + k > r1) break;
            const int left = std::max(column - k, c0), right = std::min(column + k, c1);
            for (const int r : {row - k, row + k}) {
                if (r >= r0 && r <= r1 && left <= right) scan(r, left, right);
                if (k == 0) break;
            }
            for (int r = std::max(row - k + 1, r0); r <= std::min(row + k - 1, r1); ++r) {
                if (column - k >= c0) scan(r, column - k, column - k);
                if (column + k <= c1) scan(r, column + k, column + k);
            }
        }
        return best;
    }

private:
    // Clamped while still floating point: a query far larger than a short
    // shoreline's cells lies billions of cells away.
    [[nodiscard]] std::pair<int, int> range(double low, double high, double origin, int count) const {
        const auto index = [&](double value) {
            const double cell = std::floor((value - origin) / cell_);
            return cell >= count - 1 ? count - 1 : cell > 0 ? static_cast<int>(cell) : 0;
        };
        return {index(low), index(high)};
    }

    // Each cell a segment passes through, row by row. Its extent within each
    // row is widened slightly, so a segment on a grid line lists both sides.
    template <class Action>
    void visit(const std::array<Point, 2>& segment, const Action& action) const {
        const auto [a, b] = segment;
        const double margin = cell_ * 1e-5;
        const auto [r0, r1] = range(std::min(a.y, b.y) - margin, std::max(a.y, b.y) + margin, extent_.south, rows_);
        const double dy = b.y - a.y;
        for (int r = r0; r <= r1; ++r) {
            double x0 = std::min(a.x, b.x), x1 = std::max(a.x, b.x);
            if (dy != 0 && r0 != r1) {
                const auto at = [&](double y) { return std::lerp(a.x, b.x, std::clamp((y - a.y) / dy, 0.0, 1.0)); };
                const double low = at(extent_.south + r * cell_ - margin);
                const double high = at(extent_.south + (r + 1) * cell_ + margin);
                x0 = std::min(low, high);
                x1 = std::max(low, high);
            }
            const auto [c0, c1] = range(x0 - margin, x1 + margin, extent_.west, columns_);
            for (int c = c0; c <= c1; ++c) action(static_cast<std::size_t>(r) * columns_ + c);
        }
    }

    static double segmentDistance(Point p, const std::array<Point, 2>& segment) {
        const auto [a, b] = segment;
        const double dx = b.x - a.x, dy = b.y - a.y;
        const double length = dx * dx + dy * dy;
        const double t = length > 0 ? std::clamp(((p.x - a.x) * dx + (p.y - a.y) * dy) / length, 0.0, 1.0) : 0.0;
        return std::hypot(p.x - (a.x + t * dx), p.y - (a.y + t * dy));
    }

    std::vector<std::array<Point, 2>> segments_;
    std::vector<std::size_t> start_;
    std::vector<std::uint32_t> items_;
    Bounds extent_;
    double cell_{1};
    int columns_{1}, rows_{1};
    bool scanAll_{};
};

} // namespace

class ReliefCoast::Impl {
public:
    Impl(Bounds tile, std::span<const ReliefSurfaceMask> masks, std::stop_token stop, bool shorelineDistances) {
        const auto origin = tile.center();
        const auto halfWidth = (tile.east - tile.west) * 0.5;
        const auto halfHeight = (tile.north - tile.south) * 0.5;
        tile_ = {-halfWidth, -halfHeight, halfWidth, halfHeight};
        // Keep neighboring samples available for elevation and normal interpolation.
        constexpr double padding = 1.25;
        const Bounds clipBounds{-halfWidth * padding, -halfHeight * padding,
                                halfWidth * padding, halfHeight * padding};
        const auto clip = polygon(corners(clipBounds));
        // Resolve finer charts first. Their exact coverage blocks coarse
        // classification even where the fine chart leaves material unspecified.
        // At the same scale, only earlier land and water claims take precedence.
        std::vector<SurfaceClaim> claims;
        std::vector<Area> groupCoverage;
        auto group = masks.front().resolutionGroup;
        for (const auto& mask : masks) {
            if (stop.stop_requested()) return;
            if (mask.resolutionGroup != group) {
                for (auto& coverage : groupCoverage) {
                    claims.push_back({std::move(coverage), ReliefMaterial::inferred});
                }
                groupCoverage.clear();
                group = mask.resolutionGroup;
            }
            if (group != masks.back().resolutionGroup && !mask.coverageWkb.empty()) {
                auto coverage = prepare(decode(mask.coverageWkb, origin, clipBounds, clip.get()));
                if (coverage.geometry) groupCoverage.push_back(std::move(coverage));
            }
            auto dry = bounded(decode(mask.landWkb, origin, clipBounds, clip.get()));
            auto wet = bounded(decode(mask.waterWkb, origin, clipBounds, clip.get()));
            if (!dry.geometry && !wet.geometry) continue;
            const auto claimed = overlappingClaims(claims, dry, wet);
            auto ownDry = prepare(polygonal(difference(std::move(dry.geometry), claimed.get())));
            auto ownWet = prepare(polygonal(difference(
                difference(std::move(wet.geometry), claimed.get()), ownDry.geometry.get())));
            if (ownDry.geometry) claims.push_back({std::move(ownDry), ReliefMaterial::land});
            if (ownWet.geometry) claims.push_back({std::move(ownWet), ReliefMaterial::water});
        }
        std::vector<Geometry> land, water;
        for (auto& [area, type] : claims) {
            if (type == ReliefMaterial::inferred) continue;
            area.prepared.reset();
            auto& material = type == ReliefMaterial::land ? land : water;
            material.push_back(std::move(area.geometry));
        }
        land_ = prepare(polygonal(unionOf(std::move(land))));
        water_ = prepare(polygonal(unionOf(std::move(water))));
        if (shorelineDistances && land_.geometry && water_.geometry) {
            const auto dryEdge = checked(GEOSBoundary_r(handle(), land_.geometry.get()), "find charted land boundary");
            const auto wetEdge = checked(GEOSBoundary_r(handle(), water_.geometry.get()), "find charted water boundary");
            auto coast = checked(GEOSIntersection_r(handle(), dryEdge.get(), wetEdge.get()), "find charted shoreline");
            // Land and water that do not meet share an empty boundary, which
            // GEOS may still report as a line.
            if (GEOSGeom_getDimensions_r(handle(), coast.get()) == 1) coast_ = prepare(std::move(coast));
            if (coast_.geometry) {
                std::vector<std::array<Point, 2>> segments;
                collectSegments(coast_.geometry.get(), segments);
                shoreline_.build(std::move(segments), coast_.bounds);
            }
        }
        const auto extent = polygon(corners(tile_));
        if (covers(land_, extent.get())) uniform_ = ReliefMaterial::land;
        if (covers(water_, extent.get())) uniform_ = ReliefMaterial::water;
    }

    bool empty() const { return !land_.geometry && !water_.geometry; }
    bool hasLand() const { return static_cast<bool>(land_.geometry); }
    ReliefMaterial uniformMaterial() const { return uniform_; }

    ReliefMaterial materialAt(Point local) const {
        const Bounds pointBounds{local.x, local.y, local.x, local.y};
        if (uniform_ != ReliefMaterial::inferred &&
            local.x >= tile_.west && local.x <= tile_.east && local.y >= tile_.south && local.y <= tile_.north) {
            return uniform_;
        }
        const bool dry = land_.bounds.intersects(pointBounds);
        const bool wet = water_.bounds.intersects(pointBounds);
        if (!dry && !wet) return ReliefMaterial::inferred;
#if GEOS_VERSION_MAJOR > 3 || (GEOS_VERSION_MAJOR == 3 && GEOS_VERSION_MINOR >= 12)
        if (dry && GEOSPreparedIntersectsXY_r(handle(), land_.prepared.get(), local.x, local.y) == 1) {
            return ReliefMaterial::land;
        }
        if (wet && GEOSPreparedIntersectsXY_r(handle(), water_.prepared.get(), local.x, local.y) == 1) {
            return ReliefMaterial::water;
        }
#else
        const auto query = point(local);
        if (dry && covers(land_, query.get())) return ReliefMaterial::land;
        if (wet && covers(water_, query.get())) return ReliefMaterial::water;
#endif
        return ReliefMaterial::inferred;
    }

    std::vector<bool> cutCells(int intervals) const {
        std::vector<bool> cells(static_cast<std::size_t>(intervals) * intervals);
        const bool dense = denseArea(land_) || denseArea(water_);
        clippingIntervals_ = intervals;
        clippingEnvelopes_.assign(dense ? cells.size() : 0, {});
        const auto step = (tile_.east - tile_.west) / intervals;
        const auto markRing = [&](const GEOSGeometry* ring) {
            const auto* sequence = GEOSGeom_getCoordSeq_r(handle(), ring);
            unsigned int count{};
            if (!GEOSCoordSeq_getSize_r(handle(), sequence, &count)) {
                throw std::runtime_error("Cannot read an ENC boundary ring");
            }
            Point prior{}, priorLocal{};
            // Include both neighboring squares when an edge falls on a grid
            // line. Extra candidates are cheap and go through exact clipping.
            constexpr double margin = coastalGridMargin;
            const auto gridCell = [&](double v) { return static_cast<int>(std::floor(v)); };
            for (unsigned int i = 0; i < count; ++i) {
                Point point;
                if (!GEOSCoordSeq_getXY_r(handle(), sequence, i, &point.x, &point.y)) {
                    throw std::runtime_error("Cannot read an ENC boundary vertex");
                }
                const auto local = point;
                point = {(point.x - tile_.west) / step, (tile_.north - point.y) / step};
                if (i != 0) {
                    const auto [minY, maxY] = std::minmax(prior.y, point.y);
                    const double dy = point.y - prior.y;
                    const int first = std::max(0, gridCell(minY - margin));
                    const int last = std::min(intervals - 1, gridCell(maxY + margin));
                    for (int row = first; row <= last; ++row) {
                        const auto at = [&](double y) {
                            return std::lerp(prior.x, point.x, std::clamp((y - prior.y) / dy, 0.0, 1.0));
                        };
                        const double a = dy == 0 ? prior.x : at(row - margin);
                        const double b = dy == 0 ? point.x : at(row + 1 + margin);
                        const int left = std::max(0, gridCell(std::min(a, b) - margin));
                        const int right = std::min(intervals - 1, gridCell(std::max(a, b) + margin));
                        for (int col = left; col <= right; ++col) {
                            const auto cell = row * intervals + col;
                            cells[cell] = true;
                            if (dense) {
                                clippingEnvelopes_[cell].include(priorLocal);
                                clippingEnvelopes_[cell].include(local);
                            }
                        }
                    }
                }
                prior = point;
                priorLocal = local;
            }
        };
        for (const auto* area : {&land_, &water_}) {
            if (!area->geometry) continue;
            visitPolygons(area->geometry.get(), [&](const GEOSGeometry* polygon) {
                markRing(GEOSGetExteriorRing_r(handle(), polygon));
                for (int i = 0; i < GEOSGetNumInteriorRings_r(handle(), polygon); ++i) {
                    markRing(GEOSGetInteriorRingN_r(handle(), polygon, i));
                }
            });
        }
        return cells;
    }

    std::optional<std::vector<CoastalFace>> split(std::array<Point, 3> vertices, int column, int row,
                                                  int intervals, bool includeInferred) const {
        Bounds bounds;
        for (const auto vertex : vertices) bounds.include(vertex);
        const auto& [land, water] = clipCell(column, row, intervals, bounds);
        const bool dry = land.bounds.intersects(bounds);
        const bool wet = water.bounds.intersects(bounds);
        if (!dry && !wet) return std::nullopt;
        auto triangle = polygon(vertices);
        if (dry && covers(land, triangle.get())) return std::vector{oriented(vertices, ReliefMaterial::land)};
        if (wet && covers(water, triangle.get())) return std::vector{oriented(vertices, ReliefMaterial::water)};
        const bool meetsLand = dry && intersects(land, triangle.get());
        const bool meetsWater = wet && intersects(water, triangle.get());
        if (!meetsLand && !meetsWater) return std::nullopt;

        std::vector<CoastalFace> faces;
        const auto partition = [&](const Area& area, ReliefMaterial material, bool needRemainder) {
            const auto overlap = checked(GEOSIntersection_r(handle(), triangle.get(), area.geometry.get()),
                                         "clip relief to charted surface");
            if (GEOSGeom_getDimensions_r(handle(), overlap.get()) != 2) return;
            triangulate(overlap.get(), material, faces);
            if (needRemainder) triangle = difference(std::move(triangle), area.geometry.get());
        };
        if (meetsLand) partition(land, ReliefMaterial::land, includeInferred || meetsWater);
        if (meetsWater && triangle) partition(water, ReliefMaterial::water, includeInferred);
        if (faces.empty()) return std::nullopt;
        if (includeInferred && triangle) triangulate(triangle.get(), ReliefMaterial::inferred, faces);
        return faces;
    }

    double shorelineDistance(Point local, double limit) const {
        if (!coast_.geometry || !coast_.bounds.intersects(
                {local.x - limit, local.y - limit, local.x + limit, local.y + limit})) return limit;
        return shoreline_.distance(local, limit);
    }

private:
    bool denseArea(const Area& area) const {
        return area.geometry && GEOSGetNumCoordinates_r(handle(), area.geometry.get()) > denseCoastCoordinates;
    }

    const CoastalBlock& clipBlock(int column, int row, int intervals) const {
        constexpr int side = coastalBlockSide;
        const auto key = std::tuple{column / side, row / side, intervals};
        const auto [entry, inserted] = blocks_.try_emplace(key);
        if (!inserted) return entry->second;
        const double step = (tile_.east - tile_.west) / intervals;
        const double x = tile_.west + (column / side * side) * step;
        const double y = tile_.north - (row / side * side) * step;
        // Keep cut triangles away from block edges so all blocks reproduce
        // the same exact boundary, even along a shared grid edge.
        const auto clip = polygon(corners({x - step, y - (side + 1) * step, x + (side + 1) * step, y + step}));
        for (const auto* area : {&land_, &water_}) {
            if (intersects(*area, clip.get())) {
                auto& clipped = entry->second.areas[area == &land_ ? 0 : 1];
                clipped = prepare(polygonal(checked(
                    GEOSIntersection_r(handle(), area->geometry.get(), clip.get()), "crop coastal grid block")));
                entry->second.dense |= denseArea(clipped);
            }
        }
        return entry->second;
    }

    const std::array<Area, 2>& clipCell(int column, int row, int intervals, Bounds triangle) const {
        const auto& block = clipBlock(column, row, intervals);
        if (!block.dense || clippingIntervals_ != intervals || clippingEnvelopes_.empty() ||
            column < 0 || column >= intervals || row < 0 || row >= intervals) return block.areas;
        const auto& crossings = clippingEnvelopes_[row * intervals + column];
        if (!crossings.valid()) return block.areas;

        const double step = (tile_.east - tile_.west) / intervals;
        const double x = tile_.west + column * step;
        const double y = tile_.north - row * step;
        const double margin = step * coastalGridMargin;
        if (!Bounds{x - margin, y - step - margin, x + step + margin, y + margin}.contains(triangle)) {
            return block.areas;
        }
        const auto key = std::tuple{column, row, intervals};
        if (tightCell_ != key) {
            tightCell_ = key;
            // Keep both endpoints of every source edge that can cross the
            // cell. Clipping an edge before it reaches the terrain triangle
            // can move its intersection away from an adjacent face's seam.
            const double padding = step / 32;
            Bounds extent{x - padding, y - step - padding, x + step + padding, y + padding};
            extent.merge({crossings.west - margin, crossings.south - margin,
                          crossings.east + margin, crossings.north + margin});
            tightAreas_.reset();
            if (extent.east - extent.west < 4 * step && extent.north - extent.south < 4 * step) {
                tightAreas_ = cropCell(block.areas, extent);
            }
        }
        return tightAreas_ ? *tightAreas_ : block.areas;
    }

    std::optional<std::array<Area, 2>> cropCell(const std::array<Area, 2>& source, Bounds extent) const {
        const auto clip = polygon(corners(extent));
        std::array<Area, 2> cropped;
        for (std::size_t i = 0; i < source.size(); ++i) {
            const auto& area = source[i];
            if (!area.bounds.intersects(extent) || !intersects(area, clip.get())) continue;
            Geometry smaller(GEOSClipByRect_r(handle(), area.geometry.get(), extent.west, extent.south,
                                            extent.east, extent.north), {handle()});
            if (!smaller || GEOSisValid_r(handle(), smaller.get()) != 1) return std::nullopt;
            cropped[i] = prepare(polygonal(std::move(smaller)));
        }
        return cropped;
    }

    GEOSContextHandle_t handle() const { return context_.handle; }

    Geometry checked(GEOSGeometry* shape, const char* operation) const {
        if (!shape) throw std::runtime_error(std::string("Cannot ") + operation);
        return Geometry(shape, {handle()});
    }

    Geometry point(Point local) const {
        return checked(GEOSGeom_createPointFromXY_r(handle(), local.x, local.y), "create relief sample point");
    }

    Geometry polygon(std::span<const Point> points) const {
        const auto count = static_cast<unsigned int>(points.size());
        auto* sequence = GEOSCoordSeq_create_r(handle(), count + 1, 2);
        if (!sequence) throw std::runtime_error("Cannot allocate a relief polygon");
        for (unsigned int i = 0; i <= count; ++i) {
            const auto& [x, y] = points[i % count];
            if (!GEOSCoordSeq_setX_r(handle(), sequence, i, x) ||
                !GEOSCoordSeq_setY_r(handle(), sequence, i, y)) {
                GEOSCoordSeq_destroy_r(handle(), sequence);
                throw std::runtime_error("Cannot set a relief polygon vertex");
            }
        }
        auto ring = checked(GEOSGeom_createLinearRing_r(handle(), sequence), "create relief polygon ring");
        return checked(GEOSGeom_createPolygon_r(handle(), ring.release(), nullptr, 0), "create relief polygon");
    }

    Geometry decode(std::span<const unsigned char> wkb, Point origin, Bounds limit, const GEOSGeometry* clip) const {
        if (wkb.empty()) return {};
        OGRGeometry* result{};
        if (OGRGeometryFactory::createFromWkb(wkb.data(), nullptr, &result, wkb.size()) != OGRERR_NONE) return {};
        const OGRGeometryUniquePtr shape(result);
        if (!shape || shape->IsEmpty()) return {};
        OGREnvelope envelope;
        shape->getEnvelope(&envelope);
        const auto x = (envelope.MinX + envelope.MaxX) * 0.5;
        const auto shift = std::round((origin.x - x) / worldWidth) * worldWidth;
        const Point offset{shift - origin.x, -origin.y};
        if (!limit.intersects({envelope.MinX + offset.x, envelope.MinY + offset.y,
                              envelope.MaxX + offset.x, envelope.MaxY + offset.y})) return {};
        TranslateToTile translate(offset);
        shape->accept(&translate);
        auto local = checked(shape->exportToGEOS(handle()), "decode charted surface polygon");
        if (GEOSisValid_r(handle(), local.get()) != 1) return {};
        return polygonal(checked(GEOSIntersection_r(handle(), local.get(), clip), "crop charted surface to relief tile"));
    }

    Geometry difference(Geometry subject, const GEOSGeometry* mask) const {
        if (!subject || !mask) return subject;
        auto result = checked(GEOSDifference_r(handle(), subject.get(), mask), "resolve overlapping ENC surfaces");
        if (GEOSisEmpty_r(handle(), result.get()) == 1) return {};
        return result;
    }

    Geometry clone(const GEOSGeometry* shape) const {
        return shape ? checked(GEOSGeom_clone_r(handle(), shape), "copy ENC surface polygons") : Geometry{};
    }

    // The union of every part, in a single cascaded operation.
    Geometry unionOf(std::vector<Geometry> parts) const {
        if (parts.empty()) return {};
        if (parts.size() == 1) return std::move(parts.front());
        std::vector<GEOSGeometry*> owned;
        owned.reserve(parts.size());
        for (auto& part : parts) owned.push_back(part.release());
        const auto collection = checked(GEOSGeom_createCollection_r(handle(), GEOS_GEOMETRYCOLLECTION, owned.data(),
            static_cast<unsigned int>(owned.size())), "collect ENC surface polygons");
        return checked(GEOSUnaryUnion_r(handle(), collection.get()), "join ENC surface polygons");
    }

    Geometry overlappingClaims(std::span<const SurfaceClaim> claims, Area& dry, Area& wet) const {
        // Most bounding-box overlaps among detailed coast polygons do not
        // cover the same ground. A prepared predicate is cheaper than noding
        // these unrelated edges again in every later chart's union.
        struct Overlap {
            const Area& claim;
            bool dry;
            bool wet;
        };
        std::vector<Overlap> touching;
        const auto blocks = [&](const Area& claim, Area& area) {
            if (!area.geometry || !claim.bounds.intersects(area.bounds)) return false;
            if (claim.bounds.contains(area.bounds) && covers(claim, area.geometry.get())) {
                area.geometry.reset();
                return false;
            }
            return intersects(claim, area.geometry.get());
        };
        for (const auto& [claim, material] : claims) {
            const bool blocksDry = blocks(claim, dry);
            const bool blocksWet = blocks(claim, wet);
            if (blocksDry || blocksWet) {
                touching.push_back({claim, blocksDry, blocksWet});
            }
            if (!dry.geometry && !wet.geometry) return {};
        }
        std::vector<Geometry> parts;
        for (const auto& overlap : touching) {
            if ((dry.geometry && overlap.dry) || (wet.geometry && overlap.wet)) {
                parts.push_back(clone(overlap.claim.geometry.get()));
            }
        }
        return unionOf(std::move(parts));
    }

    // Every segment of the shoreline's lines; isolated points as zero-length segments.
    void collectSegments(const GEOSGeometry* shape, std::vector<std::array<Point, 2>>& segments) const {
        const auto type = GEOSGeomTypeId_r(handle(), shape);
        if (type == GEOS_MULTILINESTRING || type == GEOS_MULTIPOINT || type == GEOS_GEOMETRYCOLLECTION) {
            for (int i = 0; i < GEOSGetNumGeometries_r(handle(), shape); ++i) {
                collectSegments(GEOSGetGeometryN_r(handle(), shape, i), segments);
            }
            return;
        }
        if (type != GEOS_LINESTRING && type != GEOS_LINEARRING && type != GEOS_POINT) return;
        if (GEOSisEmpty_r(handle(), shape) == 1) return;
        const auto* sequence = GEOSGeom_getCoordSeq_r(handle(), shape);
        unsigned int count{};
        if (!sequence || !GEOSCoordSeq_getSize_r(handle(), sequence, &count)) {
            throw std::runtime_error("Cannot read the charted shoreline");
        }
        Point prior{};
        for (unsigned int i = 0; i < count; ++i) {
            Point current;
            if (!GEOSCoordSeq_getXY_r(handle(), sequence, i, &current.x, &current.y)) {
                throw std::runtime_error("Cannot read a charted shoreline vertex");
            }
            if (count == 1) segments.push_back({current, current});
            else if (i != 0) segments.push_back({prior, current});
            prior = current;
        }
    }

    template <class Visitor>
    void visitPolygons(const GEOSGeometry* shape, const Visitor& visit) const {
        const auto type = GEOSGeomTypeId_r(handle(), shape);
        if (type == GEOS_POLYGON) {
            if (GEOSisEmpty_r(handle(), shape) == 0) visit(shape);
        } else if (type == GEOS_MULTIPOLYGON || type == GEOS_GEOMETRYCOLLECTION) {
            for (int i = 0; i < GEOSGetNumGeometries_r(handle(), shape); ++i) {
                visitPolygons(GEOSGetGeometryN_r(handle(), shape, i), visit);
            }
        }
    }

    Geometry polygonal(Geometry shape) const {
        if (!shape || GEOSisEmpty_r(handle(), shape.get()) == 1) return {};
        const auto type = GEOSGeomTypeId_r(handle(), shape.get());
        if (type == GEOS_POLYGON || type == GEOS_MULTIPOLYGON) return shape;
        std::vector<Geometry> polygons;
        visitPolygons(shape.get(), [&](const GEOSGeometry* part) {
            polygons.push_back(checked(GEOSGeom_clone_r(handle(), part), "copy clipped ENC polygon"));
        });
        if (polygons.empty()) return {};
        if (polygons.size() == 1) return std::move(polygons.front());
        std::vector<GEOSGeometry*> parts;
        parts.reserve(polygons.size());
        for (auto& part : polygons) parts.push_back(part.release());
        return checked(GEOSGeom_createCollection_r(handle(), GEOS_MULTIPOLYGON, parts.data(),
            static_cast<unsigned int>(parts.size())), "collect clipped ENC polygons");
    }

    // A surface with its bounds but no spatial index.
    Area bounded(Geometry shape) const {
        if (!shape || GEOSisEmpty_r(handle(), shape.get()) == 1) return {};
        Bounds bounds;
        if (!GEOSGeom_getXMin_r(handle(), shape.get(), &bounds.west) ||
            !GEOSGeom_getYMin_r(handle(), shape.get(), &bounds.south) ||
            !GEOSGeom_getXMax_r(handle(), shape.get(), &bounds.east) ||
            !GEOSGeom_getYMax_r(handle(), shape.get(), &bounds.north)) {
            throw std::runtime_error("Cannot bound charted surface geometry");
        }
        return {std::move(shape), {nullptr, {handle()}}, bounds};
    }

    Area prepare(Geometry shape) const {
        auto area = bounded(std::move(shape));
        if (!area.geometry) return area;
        area.prepared = Prepared(GEOSPrepare_r(handle(), area.geometry.get()), {handle()});
        if (!area.prepared) throw std::runtime_error("Cannot index charted surface geometry");
        return area;
    }

    bool covers(const Area& area, const GEOSGeometry* geometry) const {
        return area.prepared && GEOSPreparedCovers_r(handle(), area.prepared.get(), geometry) == 1;
    }

    bool intersects(const Area& area, const GEOSGeometry* geometry) const {
        return area.prepared && GEOSPreparedIntersects_r(handle(), area.prepared.get(), geometry) == 1;
    }

    static CoastalFace oriented(std::array<Point, 3> points, ReliefMaterial material) {
        if (signedArea(points) < 0) std::swap(points[1], points[2]);
        return {points, material};
    }

    void triangulate(const GEOSGeometry* shape, ReliefMaterial material, std::vector<CoastalFace>& faces) const {
        const auto emit = [&](const GEOSGeometry* triangle) {
            const auto* ring = GEOSGetExteriorRing_r(handle(), triangle);
            const auto* coordinates = GEOSGeom_getCoordSeq_r(handle(), ring);
            std::array<Point, 3> points;
            for (unsigned int i = 0; i < points.size(); ++i) {
                if (!GEOSCoordSeq_getX_r(handle(), coordinates, i, &points[i].x) ||
                    !GEOSCoordSeq_getY_r(handle(), coordinates, i, &points[i].y)) {
                    throw std::runtime_error("Cannot read clipped relief triangle");
                }
            }
            if (signedArea(points) != 0) faces.push_back(oriented(points, material));
        };
        visitPolygons(shape, [&](const GEOSGeometry* part) {
            const auto* ring = GEOSGetExteriorRing_r(handle(), part);
            if (GEOSGetNumInteriorRings_r(handle(), part) == 0 && GEOSGetNumCoordinates_r(handle(), ring) == 4) {
                emit(part);
                return;
            }
            const auto triangles = checked(GEOSConstrainedDelaunayTriangulation_r(handle(), part),
                                           "triangulate charted coastal relief");
            visitPolygons(triangles.get(), emit);
        });
    }

    Context context_;
    Bounds tile_;
    Area land_, water_, coast_;
    SegmentIndex shoreline_;
    mutable int clippingIntervals_{};
    mutable std::vector<Bounds> clippingEnvelopes_;
    mutable std::map<std::tuple<int, int, int>, CoastalBlock> blocks_;
    mutable std::optional<std::tuple<int, int, int>> tightCell_;
    mutable std::optional<std::array<Area, 2>> tightAreas_;
    ReliefMaterial uniform_{ReliefMaterial::inferred};
};

ReliefCoast::ReliefCoast(Bounds tile, std::span<const ReliefSurfaceMask> masks, std::stop_token stop,
                         bool shorelineDistances) {
    if (!masks.empty()) impl_ = std::make_unique<Impl>(tile, masks, stop, shorelineDistances);
}

ReliefCoast::~ReliefCoast() = default;

bool ReliefCoast::empty() const { return !impl_ || impl_->empty(); }
bool ReliefCoast::hasLand() const { return impl_ && impl_->hasLand(); }

ReliefMaterial ReliefCoast::uniformMaterial() const {
    return impl_ ? impl_->uniformMaterial() : ReliefMaterial::inferred;
}

ReliefMaterial ReliefCoast::materialAt(Point local) const {
    return impl_ ? impl_->materialAt(local) : ReliefMaterial::inferred;
}

std::vector<bool> ReliefCoast::cutCells(int intervals) const {
    return impl_ ? impl_->cutCells(intervals) : std::vector<bool>{};
}

std::optional<std::vector<CoastalFace>> ReliefCoast::split(std::array<Point, 3> local, int column, int row,
                                                          int intervals, bool includeInferred) const {
    return impl_ ? impl_->split(local, column, row, intervals, includeInferred) : std::nullopt;
}

double ReliefCoast::shorelineDistance(Point local, double limit) const {
    return impl_ ? impl_->shorelineDistance(local, limit) : limit;
}

} // namespace chart
