/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "charts/spatial_partition.hpp"

#include "scheduler/resource_manager.hpp"

#include <geos_c.h>
#include <ogr_geometry.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <stdexcept>
#include <tuple>
#include <utility>
#include <vector>

namespace chart {
namespace {

constexpr double turn = 360.0;
constexpr std::size_t maxRegions = 4096;
constexpr std::size_t maxParts = 2048;
constexpr std::size_t maxIndexBytes = 16U << 20;
constexpr std::size_t maxWorkspaceBytes = 32U << 20;
constexpr std::size_t coordinateBytes = 160;

bool validPosition(double longitude, double latitude) {
    return std::isfinite(longitude) && std::isfinite(latitude) && std::abs(latitude) <= 90;
}

double nearLongitude(double longitude, double reference) {
    const double delta = longitude - reference;
    // Keep coordinates unchanged if they already belong to this world copy.
    // Subtracting and then adding the previous vertex can round an originally
    // coincident edge differently when approached from the opposite side.
    return std::abs(delta) <= turn * 0.5 ? longitude : longitude - turn * std::round(delta / turn);
}

void shiftCurve(OGRSimpleCurve& curve, double shift) {
    if (shift == 0) return;
    OGRPoint point;
    for (int i = 0; i < curve.getNumPoints(); ++i) {
        curve.getPoint(i, &point);
        point.setX(point.getX() + shift);
        curve.setPoint(i, &point);
    }
}

bool unwrapCurve(OGRSimpleCurve& curve, double reference) {
    if (curve.IsEmpty()) return true;
    double previous = reference;
    double west = reference + turn;
    double east = reference - turn;
    OGRPoint point;
    for (int i = 0; i < curve.getNumPoints(); ++i) {
        curve.getPoint(i, &point);
        if (!validPosition(point.getX(), point.getY())) return false;
        previous = nearLongitude(point.getX(), previous);
        point.setX(previous);
        curve.setPoint(i, &point);
        west = std::min(west, previous);
        east = std::max(east, previous);
    }
    if (east - west > turn) return false;
    const double center = (west + east) * 0.5;
    shiftCurve(curve, nearLongitude(center, reference) - center);
    return true;
}

bool unwrap(OGRGeometry& geometry, double reference) {
    if (geometry.IsEmpty()) return true;
    switch (wkbFlatten(geometry.getGeometryType())) {
    case wkbPoint: {
        auto& point = *geometry.toPoint();
        if (!validPosition(point.getX(), point.getY())) return false;
        point.setX(nearLongitude(point.getX(), reference));
        return true;
    }
    case wkbLineString:
        return unwrapCurve(*geometry.toLineString(), reference);
    case wkbPolygon: {
        auto& polygon = *geometry.toPolygon();
        auto* exterior = polygon.getExteriorRing();
        if (!exterior || !unwrapCurve(*exterior, reference)) return false;
        OGREnvelope envelope;
        exterior->getEnvelope(&envelope);
        for (int i = 0; i < polygon.getNumInteriorRings(); ++i) {
            if (!unwrapCurve(*polygon.getInteriorRing(i), (envelope.MinX + envelope.MaxX) * 0.5)) return false;
        }
        return true;
    }
    case wkbMultiPoint:
    case wkbMultiLineString:
    case wkbMultiPolygon:
    case wkbGeometryCollection:
        for (auto* part : *geometry.toGeometryCollection()) {
            if (!unwrap(*part, reference)) return false;
        }
        return true;
    default:
        return false;
    }
}

using Context = std::unique_ptr<GEOSContextHandle_HS, decltype(&GEOS_finish_r)>;

struct DeleteGeometry {
    GEOSContextHandle_t context{};
    void operator()(GEOSGeometry* geometry) const { GEOSGeom_destroy_r(context, geometry); }
};
struct DeletePrepared {
    GEOSContextHandle_t context{};
    void operator()(const GEOSPreparedGeometry* geometry) const { GEOSPreparedGeom_destroy_r(context, geometry); }
};
struct DeleteTree {
    GEOSContextHandle_t context{};
    void operator()(GEOSSTRtree* tree) const { GEOSSTRtree_destroy_r(context, tree); }
};
using Geometry = std::unique_ptr<GEOSGeometry, DeleteGeometry>;
using Prepared = std::unique_ptr<const GEOSPreparedGeometry, DeletePrepared>;

class Budget {
public:
    Budget(const std::shared_ptr<ResourceManager>& resources, std::size_t limit) : limit_(limit) {
        if (resources) {
            auto reservation = resources->tryReserve(ResourceKind::topology, 0);
            if (!reservation) throw ResourcePressure("Relief datum topology admission is deferred");
            charge_ = std::move(*reservation);
        }
    }

    void hold(std::size_t bytes) {
        if (bytes > limit_ - used_) throw ResourcePressure("Relief datum topology exceeds its partition budget");
        const auto total = used_ + bytes;
        if (total > charge_.bytes() && !charge_.tryGrow(total - charge_.bytes())) {
            throw ResourcePressure("Relief datum topology admission is deferred");
        }
        used_ = total;
    }

    void release(std::size_t bytes) {
        used_ -= bytes;
        // Retain the high-water reservation for the next operation in this visit.
    }

    void trim() { charge_.shrink(used_); }

private:
    ResourceReservation charge_;
    std::size_t used_{};
    std::size_t limit_;
};

std::size_t ogrBytes(const OGRGeometry& shape) {
    // WKB has two doubles per 2D coordinate. Charge object, coordinate,
    // GEOS node and input conversion storage before copying the input.
    return shape.WkbSize() * (coordinateBytes / 16) + 512;
}

struct Hold {
    Budget& budget;
    std::size_t bytes;
    Hold(Budget& b, std::size_t n) : budget(b), bytes(n) { budget.hold(bytes); }
    ~Hold() { budget.release(bytes); }
};

} // namespace

std::unique_ptr<OGRGeometry> unwrapSpatialGeometry(const OGRGeometry& geometry, double referenceLongitude) {
    if (!std::isfinite(referenceLongitude)) return {};
    auto result = std::unique_ptr<OGRGeometry>(geometry.clone());
    if (!result || !unwrap(*result, referenceLongitude)) return {};
    return result;
}

struct SpatialPartition::Impl {
    struct Region;
    struct Entry {
        const Region* region{};
        double offset{};
        Geometry envelope;
    };
    struct Region {
        std::size_t id{};
        Geometry geometry;
        Prepared prepared;
        std::array<Entry, 3> copies;
        std::size_t bytes{};
    };
    struct Part {
        Geometry geometry;
        std::vector<std::size_t> ids;
        std::size_t bytes{};
    };

    Impl(double reference, std::shared_ptr<ResourceManager> manager)
        : reference(reference), resources(std::move(manager)), indexBudget(resources, maxIndexBytes),
          context(GEOS_init_r(), GEOS_finish_r),
          tree(context ? GEOSSTRtree_create_r(context.get(), 8) : nullptr, {context.get()}) {
        if (!tree || !std::isfinite(reference)) throw std::runtime_error("Unable to initialize geographic partition");
    }

    GEOSContextHandle_t handle() const { return context.get(); }

    Geometry own(GEOSGeometry* raw, const char* operation) const {
        if (!raw) throw std::runtime_error(operation);
        return {raw, {handle()}};
    }

    static bool predicate(char value, const char* operation) {
        if (value > 1) throw std::runtime_error(operation);
        return value == 1;
    }

    int dimension(const GEOSGeometry* shape) const {
        if (predicate(GEOSisEmpty_r(handle(), shape), "Unable to test empty datum geometry")) return -1;
        const auto value = GEOSGeom_getDimensions_r(handle(), shape);
        if (value < 0) throw std::runtime_error("Unable to determine datum geometry dimension");
        return value;
    }

    std::size_t bytes(const GEOSGeometry* shape) const {
        const auto count = GEOSGetNumCoordinates_r(handle(), shape);
        if (count < 0) throw std::runtime_error("Unable to count datum geometry coordinates");
        return static_cast<std::size_t>(count) * coordinateBytes + 512;
    }

    Prepared prepared(const GEOSGeometry* shape) const {
        Prepared result(GEOSPrepare_r(handle(), shape), {handle()});
        if (!result) throw std::runtime_error("Unable to prepare datum region");
        return result;
    }

    void add(const OGRGeometry& area, std::size_t id) {
        if (sealed) throw std::logic_error("Cannot add a region to a queried geographic partition");
        if (regions.size() >= maxRegions) throw ResourcePressure("Too many datum regions in one partition");
        if (area.IsEmpty() || area.getDimension() != 2) return;
        const auto storage = ogrBytes(area) * 2 + 2048;
        indexBudget.hold(storage);
        try {
            auto aligned = unwrapSpatialGeometry(area, reference);
            if (!aligned) throw std::runtime_error("Unsupported datum region geometry");
            aligned->flattenTo2D();
            auto geometry = own(aligned->exportToGEOS(handle()), "Unable to import datum region");
            const auto type = GEOSGeomTypeId_r(handle(), geometry.get());
            if (type != GEOS_POLYGON && type != GEOS_MULTIPOLYGON) {
                throw std::runtime_error("Datum region is neither polygon nor multipolygon");
            }
            if (!predicate(GEOSisValid_r(handle(), geometry.get()), "Unable to validate datum region")) {
                throw std::runtime_error("Invalid datum region polygon");
            }
            auto region = std::make_unique<Region>();
            region->id = id;
            region->bytes = bytes(geometry.get());
            region->geometry = std::move(geometry);
            region->prepared = prepared(region->geometry.get());
            OGREnvelope envelope;
            aligned->getEnvelope(&envelope);
            for (int i = 0; i < 3; ++i) {
                const double offset = (i - 1) * turn;
                region->copies[i] = {region.get(), offset,
                    own(GEOSGeom_createRectangle_r(handle(), envelope.MinX + offset, envelope.MinY,
                                                   envelope.MaxX + offset, envelope.MaxY),
                        "Unable to index datum region")};
            }
            regions.push_back(std::move(region));
            for (auto& entry : regions.back()->copies) {
                GEOSSTRtree_insert_r(handle(), tree.get(), entry.envelope.get(), &entry);
            }
        } catch (...) {
            indexBudget.release(storage);
            indexBudget.trim();
            throw;
        }
    }

    std::vector<const Entry*> candidates(const GEOSGeometry* shape, Budget& budget) const {
        std::vector<const Entry*> entries;
        budget.hold(regions.size() * 3 * sizeof(const Entry*));
        entries.reserve(regions.size() * 3);
        query(shape, entries);
        return entries;
    }

    void query(const GEOSGeometry* shape, std::vector<const Entry*>& entries) const {
        GEOSSTRtree_query_r(handle(), tree.get(), shape, [](void* data, void* target) {
            // Capacity was reserved for every tree item. The callback cannot allocate or throw.
            static_cast<std::vector<const Entry*>*>(target)->push_back(static_cast<const Entry*>(data));
        }, &entries);
        std::sort(entries.begin(), entries.end(), [](const Entry* left, const Entry* right) {
            return std::tie(left->region->id, left->offset) < std::tie(right->region->id, right->offset);
        });
    }

    Geometry translated(const Region& region, double offset) const {
        return own(GEOSGeom_transformXY_r(handle(), region.geometry.get(),
            [](double* longitude, double*, void* context) {
                *longitude += *static_cast<const double*>(context);
                return 1;
            }, &offset), "Unable to translate datum region across the antimeridian");
    }

    void append(std::vector<Part>& target, Geometry geometry, std::span<const std::size_t> ids,
                std::optional<std::size_t> extra, int expected, Budget& budget) const {
        if (dimension(geometry.get()) != expected) return;
        const int type = GEOSGeomTypeId_r(handle(), geometry.get());
        if (type == GEOS_GEOMETRYCOLLECTION || type == GEOS_MULTILINESTRING || type == GEOS_MULTIPOLYGON) {
            Hold collection(budget, bytes(geometry.get()));
            for (int i = 0; i < GEOSGetNumGeometries_r(handle(), geometry.get()); ++i) {
                const auto* part = GEOSGetGeometryN_r(handle(), geometry.get(), i);
                if (!part) throw std::runtime_error("Unable to unpack charted constraint geometry");
                if (dimension(part) != expected) continue;
                append(target, own(GEOSGeom_clone_r(handle(), part), "Unable to copy charted constraint geometry"),
                       ids, extra, expected, budget);
            }
            return;
        }
        const bool addId = extra && (ids.empty() || ids.back() != *extra);
        const auto storage = bytes(geometry.get()) + (ids.size() + addId) * sizeof(std::size_t);
        budget.hold(storage);
        std::vector<std::size_t> membership;
        membership.reserve(ids.size() + addId);
        membership.assign(ids.begin(), ids.end());
        if (addId) membership.push_back(*extra);
        push(target, {std::move(geometry), std::move(membership), storage}, budget);
    }

    static void push(std::vector<Part>& target, Part part, Budget& budget) {
        if (target.size() >= maxParts) throw ResourcePressure("Too many topology pieces in the datum partition");
        if (target.size() == target.capacity()) {
            const auto capacity = std::min(maxParts, std::max<std::size_t>(4, target.capacity() * 2));
            budget.hold(capacity * sizeof(Part));
            target.reserve(capacity);
            budget.release((capacity > 4 ? capacity / 2 : 0) * sizeof(Part));
        }
        target.push_back(std::move(part));
    }

    void overlay(std::vector<Part>& parts, std::vector<Part>& next, const Entry& entry, int expected,
                 Budget& budget, std::stop_token stop) const {
        const auto& region = *entry.region;
        Hold regionWork(budget, entry.offset ? region.bytes * 2 : 0);
        const auto moved = entry.offset ? translated(region, entry.offset) : Geometry{};
        const auto movedPrepared = moved ? prepared(moved.get()) : Prepared{};
        const auto* mask = moved ? moved.get() : region.geometry.get();
        const auto* predicateShape = moved ? movedPrepared.get() : region.prepared.get();
        for (auto& part : parts) {
            if (stop.stop_requested()) return;
            if (!predicate(GEOSPreparedIntersects_r(handle(), predicateShape, part.geometry.get()),
                           "Unable to test datum area intersection")) {
                push(next, std::move(part), budget);
                continue;
            }
            if (predicate(GEOSPreparedCovers_r(handle(), predicateShape, part.geometry.get()),
                          "Unable to test datum area coverage")) {
                if (part.ids.empty() || part.ids.back() != region.id) {
                    const auto storage = (part.ids.size() + 1) * sizeof(std::size_t);
                    // Vector growth can leave old and new memberships live during the copy.
                    budget.hold(storage);
                    part.ids.reserve(part.ids.size() + 1);
                    part.ids.push_back(region.id);
                    budget.release(storage - sizeof(std::size_t));
                    part.bytes += sizeof(std::size_t);
                }
                push(next, std::move(part), budget);
                continue;
            }
            // GEOS owns the temporary noding and overlay allocations. Budget
            // several copies of both operands before invoking it, then charge
            // the actual retained output coordinate count.
            Hold operation(budget, (part.bytes + region.bytes) * 4);
            auto inside = own(GEOSIntersection_r(handle(), part.geometry.get(), mask), "Unable to intersect datum area");
            if (dimension(inside.get()) != expected) {
                push(next, std::move(part), budget);
                continue;
            }
            append(next, std::move(inside), part.ids, region.id, expected, budget);
            auto outside = own(GEOSDifference_r(handle(), part.geometry.get(), mask), "Unable to subtract datum area");
            append(next, std::move(outside), part.ids, {}, expected, budget);
            part.geometry.reset();
            part.ids = {};
            budget.release(part.bytes);
        }
        parts.clear();
        parts.swap(next);
    }

    void visitPart(const OGRGeometry& subject, const Visitor& visitor, std::stop_token stop) const {
        if (subject.IsEmpty() || stop.stop_requested()) return;
        const auto expected = subject.getDimension();
        if (expected == 1 && subject.toLineString()->get_Length() <= 0) return;
        Budget budget(resources, maxWorkspaceBytes);
        Hold input(budget, ogrBytes(subject));
        auto geometry = own(subject.exportToGEOS(handle()), "Unable to import charted constraint geometry");
        if (!predicate(GEOSisValid_r(handle(), geometry.get()), "Unable to validate charted constraint geometry")) {
            throw std::runtime_error("Invalid charted constraint geometry");
        }
        const auto entries = candidates(geometry.get(), budget);
        if (entries.empty()) {
            visitor(subject, {});
            return;
        }
        std::vector<Part> parts;
        std::vector<Part> next;
        append(parts, std::move(geometry), {}, {}, expected, budget);
        for (const auto* entry : entries) {
            if (stop.stop_requested()) return;
            overlay(parts, next, *entry, expected, budget, stop);
        }
        for (const auto& part : parts) {
            if (stop.stop_requested()) return;
            if (part.ids.empty() && parts.size() == 1) {
                visitor(subject, {});
                return;
            }
            Hold output(budget, part.bytes);
            std::unique_ptr<OGRGeometry> result(OGRGeometryFactory::createFromGEOS(handle(), part.geometry.get()));
            if (!result) throw std::runtime_error("Unable to export clipped charted constraint geometry");
            visitor(*result, part.ids);
        }
    }

    std::vector<std::size_t> covering(double longitude, double latitude) const {
        if (!validPosition(longitude, latitude)) return {};
        sealed = true;
        if (regions.empty()) return {};
        longitude = nearLongitude(longitude, reference);
        // Candidate scratch is allocated once per immutable partition. It is
        // charged with the resident topology, and never leaves this thread.
        if (pointEntries.capacity() == 0) {
            const auto count = regions.size() * 3;
            indexBudget.hold(count * sizeof(const Entry*));
            pointEntries.reserve(count);
        }
        pointEntries.clear();
        const auto point = own(GEOSGeom_createPointFromXY_r(handle(), longitude, latitude),
                               "Unable to locate charted point");
        query(point.get(), pointEntries);
        std::vector<std::size_t> membership;
        for (const auto* entry : pointEntries) {
            const auto& region = *entry->region;
            if (!membership.empty() && membership.back() == region.id) continue;
#if GEOS_VERSION_MAJOR > 3 || (GEOS_VERSION_MAJOR == 3 && GEOS_VERSION_MINOR >= 12)
            // For a polygon and point, intersects is equivalent to covers.
            const auto covered = GEOSPreparedIntersectsXY_r(handle(), region.prepared.get(),
                                                          longitude - entry->offset, latitude);
#else
            const auto shifted = entry->offset
                ? own(GEOSGeom_createPointFromXY_r(handle(), longitude - entry->offset, latitude),
                      "Unable to translate charted point") : Geometry{};
            const auto covered = GEOSPreparedCovers_r(handle(), region.prepared.get(),
                                                     shifted ? shifted.get() : point.get());
#endif
            if (predicate(covered, "Unable to resolve datum at charted point")) membership.push_back(region.id);
        }
        return membership;
    }

    void visit(const OGRGeometry& subject, const Visitor& visitor, std::stop_token stop) const {
        if (stop.stop_requested() || subject.IsEmpty()) return;
        sealed = true;
        switch (wkbFlatten(subject.getGeometryType())) {
        case wkbMultiPoint:
        case wkbMultiLineString:
        case wkbMultiPolygon:
        case wkbGeometryCollection:
            for (const auto* part : *subject.toGeometryCollection()) visit(*part, visitor, stop);
            return;
        default:
            break;
        }
        Budget budget(resources, maxWorkspaceBytes);
        Hold copy(budget, ogrBytes(subject));
        const auto aligned = unwrapSpatialGeometry(subject, reference);
        if (!aligned) throw std::runtime_error("Unsupported charted constraint geometry");
        if (wkbFlatten(aligned->getGeometryType()) == wkbPoint) {
            const auto& point = *aligned->toPoint();
            visitor(point, covering(point.getX(), point.getY()));
            return;
        }
        visitPart(*aligned, visitor, stop);
    }

    double reference;
    std::shared_ptr<ResourceManager> resources;
    mutable Budget indexBudget;
    Context context;
    std::vector<std::unique_ptr<Region>> regions;
    std::unique_ptr<GEOSSTRtree, DeleteTree> tree;
    mutable std::vector<const Entry*> pointEntries;
    mutable bool sealed{};
};

SpatialPartition::SpatialPartition(double referenceLongitude, std::shared_ptr<ResourceManager> resources)
    : impl_(std::make_unique<Impl>(referenceLongitude, std::move(resources))) {}

SpatialPartition::~SpatialPartition() = default;

void SpatialPartition::add(const OGRGeometry& area, std::size_t region) {
    impl_->add(area, region);
}

std::vector<std::size_t> SpatialPartition::covering(double longitude, double latitude) const {
    return impl_->covering(longitude, latitude);
}

void SpatialPartition::visit(const OGRGeometry& subject, const Visitor& visitor, std::stop_token stop) const {
    impl_->visit(subject, visitor, stop);
}

} // namespace chart
