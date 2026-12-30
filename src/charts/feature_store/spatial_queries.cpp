/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "charts/feature_store/impl.hpp"
#include "charts/feature_store/query.hpp"
#include "charts/spatial_partition.hpp"
#include "scheduler/parallel.hpp"
#include <atomic>
#include <unordered_set>
#include <cpl_string.h>
#include <ogr_geometry.h>
#include <ogr_spatialref.h>
#include <cmath>
#include <numbers>
#include <numeric>
#include <tuple>
#include <thread>

namespace chart {

namespace {

constexpr double radians = std::numbers::pi / 180;
constexpr double earthRadiusMetres = 6371008.8;
constexpr double metresPerNm = 1852;

} // namespace

// A slightly larger radius for the spherical index envelope covers the
// ellipsoid used by the azimuthal distance query. The final check uses metres.
FeatureQueryExtent feature_store_detail::searchExtent(double lon, double lat, double metres) {
    const auto radius = std::min(metres * 1.01 / earthRadiusMetres, std::numbers::pi);
    const auto south = std::max(-90.0, lat - radius / radians);
    const auto north = std::min(90.0, lat + radius / radians);
    if (south <= -90 || north >= 90) return {-180, south, 180, north};
    const auto longitude = std::asin(std::clamp(std::sin(radius) / std::cos(lat * radians), 0.0, 1.0)) / radians;
    return {std::remainder(lon - longitude, 360), south, std::remainder(lon + longitude, 360), north};
}

std::unique_ptr<OGRGeometry> feature_store_detail::readGeometry(std::span<const std::uint8_t> geometry) {
    if (geometry.empty()) return {};
    OGRGeometry* raw{};
    const auto error = OGRGeometryFactory::createFromWkb(geometry.data(), nullptr, &raw, geometry.size(), wkbVariantIso);
    if (error != OGRERR_NONE) return {};
    return std::unique_ptr<OGRGeometry>(raw);
}

using namespace feature_store_detail;

namespace {

// Only the portion of the projected geometry inside the search disk can
// affect a hit. Replace a run by its chord when all projected vertices
// lie in one convex ball disjoint from that disk. This preserves both
// distances inside the disk and ring winding there, including holes.
// Work on the disposable query copy, never the stored geometry.
class NearbyProjection {
    double lon_, lat_, radius_;

    bool local(double x, double y) const {
        return std::abs(x - lon_) <= 20 && std::abs(y - lat_) <= 20 && std::abs(y) <= 85;
    }

    // A conservative L1 radius in degrees around a vertex. On the local
    // patch, WGS84 length is >= 110 km per spherical degree. The longitude
    // bound follows from haversine with the smaller endpoint cosine and
    // sin(t)/t > 0.99 for t <= 10 degrees. Round down to 100 km.
    double reach(double x, double y) const {
        if (!local(x, y)) return 0;
        const double lower = 100000 * std::max(std::abs(y - lat_), std::abs(x - lon_) *
            std::cos(std::max(std::abs(y), std::abs(lat_)) * radians));
        // A meridian + parallel path is < 4500 km from the origin.
        // Azimuthal equidistant transverse scale is bounded by t/sin(t)
        // with t = distance / 6300 km, hence < 2. Coordinate travel costs
        // <= 112 km per degree. Leave a metre of numerical margin.
        return (lower - radius_ - 1) / 224000;
    }

    bool outside(const OGRGeometry& geometry) const {
        OGREnvelope b;
        geometry.getEnvelope(&b);
        if (!local(b.MinX, b.MinY) || !local(b.MaxX, b.MaxY)) return false;
        const auto limit = reach((b.MinX + b.MaxX) * .5, (b.MinY + b.MaxY) * .5);
        return (b.MaxX - b.MinX + b.MaxY - b.MinY) * .5 < limit;
    }

    void compact(OGRLineString& line) const {
        const int n = line.getNumPoints();
        if (n < 12) return;
        int output = 1;
        for (int i = 0; i < n - 1;) {
            const auto x = line.getX(i), y = line.getY(i);
            const double limit = reach(x, y);
            int end = i + 1;
            if (limit > 0) {
                int j = end;
                while (j < n && local(line.getX(j), line.getY(j)) &&
                       std::abs(line.getX(j) - x) + std::abs(line.getY(j) - y) < limit) ++j;
                end = std::max(end, j - 1);
            }
            // Leave enough coordinates for a closed linear ring.
            if (output < 3) end = std::min(end, n - 4 + output);
            if (output != end) line.setPoint(output, line.getX(end), line.getY(end));
            ++output;
            i = end;
        }
        if (output < n) line.setNumPoints(output);
    }

public:
    NearbyProjection(double lon, double lat, double radius) : lon_(lon), lat_(lat), radius_(radius) {}

    void compact(OGRGeometry& geometry) const {
        if (geometry.IsMeasured() || geometry.Is3D()) return;
        switch (wkbFlatten(geometry.getGeometryType())) {
        case wkbLineString:
            compact(*geometry.toLineString());
            break;
        case wkbPolygon: {
            auto& polygon = *geometry.toPolygon();
            for (int i = polygon.getNumInteriorRings(); i > 0; --i) {
                auto& hole = *polygon.getInteriorRing(i - 1);
                if (outside(hole)) polygon.removeRing(i);
                else compact(hole);
            }
            if (auto* ring = polygon.getExteriorRing()) compact(*ring);
            break;
        }
        case wkbGeometryCollection:
        case wkbMultiPolygon:
        case wkbMultiLineString: {
            auto& collection = *geometry.toGeometryCollection();
            for (int i = collection.getNumGeometries() - 1; i >= 0; --i) {
                auto& part = *collection.getGeometryRef(i);
                if (outside(part)) collection.removeGeometry(i);
                else compact(part);
            }
            break;
        }
        default: break;
        }
    }
};

std::unique_ptr<OGRGeometry> extentGeometry(FeatureQueryExtent extent) {
    if (extent.west == extent.east && extent.south == extent.north) {
        return std::make_unique<OGRPoint>(extent.west, extent.south);
    }
    if (extent.west == extent.east || extent.south == extent.north) {
        auto line = std::make_unique<OGRLineString>();
        line->addPoint(extent.west, extent.south);
        line->addPoint(extent.east, extent.north);
        return line;
    }
    OGRLinearRing ring;
    ring.addPoint(extent.west, extent.south);
    ring.addPoint(extent.east, extent.south);
    ring.addPoint(extent.east, extent.north);
    ring.addPoint(extent.west, extent.north);
    ring.closeRings();
    auto polygon = std::make_unique<OGRPolygon>();
    if (polygon->addRing(&ring) != OGRERR_NONE) throw std::runtime_error("Cannot construct feature search extent");
    return polygon;
}

class GeometryExtent {
public:
    enum class Longitude { wrapped, continuous };

    explicit GeometryExtent(FeatureQueryExtent extent, Longitude longitude = Longitude::wrapped) {
        if (!OGRGeometryFactory::haveGEOS()) throw std::runtime_error("Exact spatial queries require GDAL with GEOS");
        if (longitude == Longitude::continuous) {
            if (extent.west > extent.east) extent.east += 360;
            longitudeReference_ = std::midpoint(extent.west, extent.east);
            first_ = extentGeometry(extent);
            second_ = extentGeometry({extent.west - 360, extent.south, extent.east - 360, extent.north});
            third_ = extentGeometry({extent.west + 360, extent.south, extent.east + 360, extent.north});
            return;
        }
        if (extent.west <= extent.east) {
            first_ = extentGeometry(extent);
        } else {
            first_ = extentGeometry({extent.west, extent.south, 180, extent.north});
            second_ = extentGeometry({-180, extent.south, extent.east, extent.north});
        }
        wrapOptions_.SetNameValue("WRAPDATELINE", "YES");
    }

    std::optional<bool> intersects(std::span<const std::uint8_t> geometry) {
        auto candidate = readGeometry(geometry);
        if (!candidate) return std::nullopt;
        if (candidate->IsEmpty()) return false;
        if (candidate->hasCurveGeometry()) {
            candidate.reset(candidate->getLinearGeometry());
            if (!candidate) return std::nullopt;
        }
        if (longitudeReference_) {
            // Match the partition's shortest-edge unwrapping and adjacent world copies.
            const auto aligned = unwrapSpatialGeometry(*candidate, *longitudeReference_);
            if (!aligned) return std::nullopt;
            return first_->Intersects(aligned.get()) || second_->Intersects(aligned.get()) ||
                third_->Intersects(aligned.get());
        }
        OGREnvelope bounds;
        candidate->getEnvelope(&bounds);
        if (bounds.MinX < -170 && bounds.MaxX > 170) {
            auto wrapped = std::unique_ptr<OGRGeometry>(
                OGRGeometryFactory::transformWithOptions(candidate.get(), nullptr, wrapOptions_.List(), wrapCache_));
            if (wrapped) candidate = std::move(wrapped);
        }
        return first_->Intersects(candidate.get()) || (second_ && second_->Intersects(candidate.get()));
    }

private:
    std::optional<double> longitudeReference_;
    std::unique_ptr<OGRGeometry> first_;
    std::unique_ptr<OGRGeometry> second_;
    std::unique_ptr<OGRGeometry> third_;
    CPLStringList wrapOptions_;
    OGRGeometryFactory::TransformWithOptionsCache wrapCache_;
};

} // namespace

std::optional<ChartDataset> FeatureStore::subset(const DatasetVersionRef& version, FeatureQueryExtent extent,
                                                 std::size_t limit, std::stop_token stop) const {
    if (!shards_.empty()) return route(version.source, version.member).subset(version, extent, limit, stop);
    if (!validExtent(extent)) throw std::invalid_argument("Invalid feature search extent");
    checkStop(stop);
    const std::lock_guard lock(impl_->mutex);
    const auto db = impl_->database.get();
    const DatasetSnapshot snapshot(db, impl_->statements, version.source, version.member, version.fingerprint);
    if (!snapshot.recordCount()) return std::nullopt;
    ChartDataset result{snapshot.metadata(), {}};
    if (limit == 0) return result;

    GeometryExtent shape(extent);
    std::vector<sqlite3_int64> pending;
    std::unordered_set<sqlite3_int64> selected;
    {
        const FeatureSearch query{{}, {}, extent};
        const Statement candidates(db, "SELECT f.ordinal, f.id" + matching(query,
            {}, false) + " AND d.id = ?7 ORDER BY f.ordinal");
        // Keep the spatial ordering step small even when the matching records
        // have large WKB and only a few exact intersections are requested.
        const Statement geometry(db, std::string(geometryById));
        bindQuery(candidates, query);
        candidates.bind(7, snapshot.id());
        while (pending.size() < limit && candidates.row()) {
            checkStop(stop);
            geometry.bind(1, candidates.integer(1));
            if (!geometry.row()) invalidModel();
            const bool matches = shape.intersects(impl_->forms.geometry(geometry, 0, 1, 2, 3, 4)).value_or(false);
            geometry.reset();
            if (matches) {
                const auto ordinal = candidates.integer(0);
                pending.push_back(ordinal);
                selected.insert(ordinal);
            }
        }
    }

    const RecordLookup lookup(db, snapshot, impl_->forms);
    std::vector<std::pair<sqlite3_int64, ChartFeature>> records;
    for (std::size_t i = 0; i < pending.size(); ++i) {
        checkStop(stop);
        const auto ordinal = pending[i];
        auto record = lookup.record(ordinal);
        for (const auto& link : record.links) {
            checkStop(stop);
            const auto target = lookup.locate(link.kind, link.targetId, link.targetLayer);
            if (target.resolution == LinkResolution::resolved && selected.insert(target.ordinal).second) {
                pending.push_back(target.ordinal);
            }
        }
        records.emplace_back(ordinal, std::move(record));
    }
    std::ranges::sort(records, {}, &std::pair<sqlite3_int64, ChartFeature>::first);
    result.features.reserve(records.size());
    for (auto& [ordinal, record] : records) result.features.push_back(std::move(record));
    return result;
}

bool FeatureStore::visitVersionSpatialRecords(const DatasetVersionRef& version, FeatureQueryExtent extent,
    std::span<const std::string_view> types,
    const std::function<void(std::size_t, const ChartFeature&)>& visitor, std::stop_token stop) const {
    if (!shards_.empty()) return route(version.source, version.member).visitVersionSpatialRecords(version, extent, types, visitor, stop);
    if (!validExtent(extent)) throw std::invalid_argument("Invalid feature search extent");
    checkStop(stop);
    const std::lock_guard lock(impl_->mutex);
    auto* db = impl_->database.get();
    const sqlite::Progress progress(db, 512, stop);

    const DatasetSnapshot snapshot(db, impl_->statements, version.source, version.member, version.fingerprint);
    const auto count = snapshot.recordCount();
    if (!count) return false;

    // Keep the ordered result to identifiers so SQLite never sorts feature blobs.
    std::string classes;
    if (!types.empty()) {
        std::string parameters;
        for (std::size_t i = 0; i < types.size(); ++i) {
            if (i != 0) parameters += ',';
            parameters += '?' + std::to_string(i + 8);
        }
        classes = " AND (f.type IN (" + parameters + ") OR f.source_type IN (" + parameters + "))";
    }
    const FeatureSearch query{{}, {}, extent};
    // A detailed relief tile usually touches a small fraction of a cell. SQLite's
    // generic join plan walks every feature in the version and probes the R-tree
    // by rowid. Drive the join from spatial hits when that is the smaller scan.
    std::string from;
    if (extent.west <= extent.east && *count >= 256) {
        const Statement many(db, std::string(localBoxes) + " LIMIT 1 OFFSET ?5");
        bindQuery(many, query);
        many.bind(5, static_cast<sqlite3_int64>(std::min<std::size_t>(2048, *count / 8)));
        if (!many.row()) {
            from = " FROM (" + std::string(localBoxes) + ") e CROSS JOIN dataset_record f ON f.id = e.id"
                   " WHERE f.dataset_id = ?7 AND f.name IS NOT NULL";
        }
    }
    if (from.empty()) {
        from = matching(query, {}, false, true) + " AND d.id = ?7";
    }
    const Statement candidates(db, "SELECT f.ordinal, f.id" + from + classes + " ORDER BY f.ordinal");
    const Statement sizes(db, R"sql(
        SELECT r.workspace, coalesce(abs(r.wkb_bytes), length(r.geometry)), r.header_bytes, (SELECT coalesce(sum(384 + length(CAST(l.target_layer AS BLOB)) +
            length(CAST(l.target_id AS BLOB)) + length(CAST(l.association AS BLOB)) + length(CAST(l.role AS BLOB))), 0) FROM dataset_link l
            WHERE l.dataset_id = r.dataset_id AND l.record_ordinal = r.ordinal)
        FROM dataset_record r WHERE r.id = ?1
    )sql");
    const Statement geometry(db, std::string(geometryById));
    bindQuery(candidates, query);
    candidates.bind(7, snapshot.id());
    for (std::size_t i = 0; i < types.size(); ++i) candidates.bindSymbol(static_cast<int>(i + 8), types[i]);
    const RecordLookup lookup(db, snapshot, impl_->forms);
    GeometryExtent shape(extent, GeometryExtent::Longitude::continuous);
    // The candidate statement holds one read snapshot for the whole visit.
    const StoredForms::EdgeScope edges(impl_->forms);
    bool complete = true;
    while (candidates.row()) {
        checkStop(stop);
        const auto ordinal = candidates.integer(0);
        const auto id = candidates.integer(1);
        if (ordinal < 0 || static_cast<std::size_t>(ordinal) >= *count) invalidModel();
        ResourceReservation recordCharge;
        if (impl_->resources) {
            sizes.bind(1, id);
            if (!sizes.row()) invalidModel();
            // Includes decoded geometry for the exact predicate and space for the
            // decoded model and link identifiers retained during the callback.
            const auto bytes = recordWorkspace(sizes, 4096, {1, 8, 2, 1});
            sizes.reset();
            auto charge = impl_->resources->tryReserve(ResourceKind::query, bytes);
            if (!charge) throw ResourcePressure("Chart spatial record working memory");
            recordCharge = std::move(*charge);
        }
        geometry.bind(1, id);
        if (!geometry.row()) invalidModel();
        const auto matches = geometry.null(1) ? shape.intersects(geometry.bytes(0))
                                              : shape.intersects(impl_->forms.geometry(geometry, 0, 1, 2, 3, 4));
        geometry.reset();
        if (!matches) complete = false;
        else if (*matches) visitor(static_cast<std::size_t>(ordinal), lookup.record(ordinal));
    }
    checkStop(stop);
    return complete;
}

std::vector<NearbyFeature> FeatureStore::nearby(double lon, double lat, double radiusNm,
                                                std::string_view type, std::size_t limit) const {
    if (!(lon >= -180 && lon <= 180 && lat >= -90 && lat <= 90 && radiusNm > 0 &&
          radiusNm <= std::numbers::pi * earthRadiusMetres / metresPerNm)) {
        throw std::invalid_argument("Invalid nearby feature position or radius");
    }
    if (limit == 0) return {};
    const auto less = [](const NearbyFeature& left, const NearbyFeature& right) {
        return std::tie(left.distanceNm, left.feature.source, left.feature.member, left.feature.sourceId) <
               std::tie(right.distanceNm, right.feature.source, right.feature.member, right.feature.sourceId);
    };
    if (!shards_.empty()) {
        return queryShards(shards_, limit, [&](const FeatureStore& store) {
            return store.nearby(lon, lat, radiusNm, type, limit);
        }, less);
    }
    OGRSpatialReference wgs84;
    wgs84.SetWellKnownGeogCS("WGS84");
    wgs84.SetAxisMappingStrategy(OAMS_TRADITIONAL_GIS_ORDER);
    OGRSpatialReference local(wgs84);
    local.SetAE(lat, lon, 0, 0);
    using Transform = std::unique_ptr<OGRCoordinateTransformation, decltype(&OCTDestroyCoordinateTransformation)>;
    const Transform transform(OGRCreateCoordinateTransformation(&wgs84, &local), OCTDestroyCoordinateTransformation);
    if (!transform) throw std::runtime_error("Cannot create nearby feature projection");

    const std::lock_guard lock(impl_->mutex);
    const auto active = impl_->beginVisibleRead();
    const auto radiusMetres = radiusNm * metresPerNm;
    const FeatureSearch query{{}, std::string(type), searchExtent(lon, lat, radiusMetres)};
    const Statement rows(impl_->database.get(), "SELECT " + std::string(summaries) + ", f.geometry, f.wkb_bytes, " +
                         std::string(derivedOwner) + ", f.dataset_id, f.ordinal" + matching(query));
    bindQuery(rows, query);
    const NearbyProjection projection(lon, lat, radiusMetres);
    const OGRPoint origin(0, 0);
    std::vector<NearbyFeature> nearby;
    while (rows.row()) {
        const auto shape = readGeometry(impl_->forms.geometry(rows, 12, 13, 14, 15, 16));
        if (!shape) continue;
        projection.compact(*shape);
        if (shape->IsEmpty()) continue;
        if (shape->transform(transform.get()) != OGRERR_NONE) continue;
        const auto distance = shape->Distance(&origin);
        if (distance < 0 || !std::isfinite(distance) || distance > radiusMetres) continue;
        NearbyFeature match{summary(rows), distance / metresPerNm};
        if (nearby.size() == limit) {
            if (!less(match, nearby.front())) continue;
            std::pop_heap(nearby.begin(), nearby.end(), less);
            nearby.pop_back();
        }
        nearby.push_back(std::move(match));
        std::push_heap(nearby.begin(), nearby.end(), less);
    }
    std::sort_heap(nearby.begin(), nearby.end(), less);
    return nearby;
}

// One R-tree scan for all proposal classes. Decode each geometry once,
// grouping the hits by dataset to reuse its extensions and boundary edges.
// No association resolution, coverage claims or navigation evidence.
bool FeatureStore::visitPlanningFeatures(FeatureQueryExtent extent, std::span<const std::string_view> types,
        std::size_t limit, const std::function<bool(const StoredDatasetMetadata&, const ChartFeature&)>& visitor,
        std::stop_token stop, unsigned workers, const RecordFilter& wanted) const {
    if (!validExtent(extent) || extent.west > extent.east || limit > 1000000 || types.empty() || types.size() > 192)
        throw std::invalid_argument("Invalid regional planning scan");
    if (!shards_.empty()) {
        std::atomic<std::int64_t> left{static_cast<std::int64_t>(limit)};
        std::atomic<std::size_t> next{};
        std::atomic<bool> complete{true};
        runWorkers(std::min<unsigned>(std::max(1U, workers), static_cast<unsigned>(shards_.size())), [&] {
            const auto count = [&](const auto& dataset, const auto& record) {
                return left.fetch_sub(1, std::memory_order_relaxed) > 0 && complete.load(std::memory_order_relaxed) &&
                    visitor(dataset, record);
            };
            for (auto i = next.fetch_add(1); complete && i < shards_.size(); i = next.fetch_add(1))
                if (!shards_[i]->visitPlanningFeatures(extent, types, limit, count, stop, 1, wanted)) complete = false;
        });
        return complete;
    }
    const std::lock_guard lock(impl_->mutex);
    auto* db = impl_->database.get();
    const sqlite::Progress progress(db, 512, stop);
    auto read = impl_->beginVisibleRead(stop);
    // Rows of a dataset follow each other. Reading them in this order needs few
    // passes over the file, and a filter saves most of them.
    std::vector<sqlite3_int64> rows;
    const Statement boxes(db, localBoxes, &impl_->statements);
    bindQuery(boxes, FeatureSearch{{}, {}, extent});
    while (boxes.row())
        if (!wanted || wanted(*this, boxes.integer(0))) rows.push_back(boxes.integer(0));
    std::ranges::sort(rows);
    const std::unordered_set<std::string_view> classes(types.begin(), types.end());
    const Statement row(db, "SELECT dataset_id, ordinal, type, source_type FROM dataset_record WHERE id = ?1 AND name IS NOT NULL",
        &impl_->statements);
    const Statement dataset(db, "SELECT d.source, d.member, d.fingerprint FROM dataset d "
        "JOIN visible_dataset v ON v.id = d.id WHERE d.id = ?1", &impl_->statements);
    const StoredForms::EdgeScope edges(impl_->forms);
    for (std::size_t i = 0; i < rows.size();) {
        // Skip to the next record of one of the classes.
        const auto read = [&] {
            row.reset();
            row.bind(1, rows[i++]);
            return row.row() && (classes.contains(row.symbolView(2)) || classes.contains(row.symbolView(3)));
        };
        if (stop.stop_requested()) return false;
        if (!read()) continue;
        const auto id = row.integer(0);
        dataset.reset();
        dataset.bind(1, id);
        const bool visible = dataset.row();
        const auto source = visible ? dataset.text(0) : "", member = visible ? dataset.text(1) : "";
        std::optional<DatasetSnapshot> snapshot;
        std::optional<RecordLookup> lookup;
        StoredDatasetMetadata metadata;
        if (visible) {
            snapshot.emplace(db, impl_->statements, source, member, dataset.text(2));
            if (!snapshot->available() || snapshot->id() != id) return false;
            metadata = snapshot->summary();
            lookup.emplace(db, *snapshot, impl_->forms);
        }
        for (;;) {
            if (visible) {
                if (stop.stop_requested() || !limit) return false;
                --limit;
                if (!visitor(metadata, lookup->record(row.integer(1), false))) return false;
            }
            bool found = false;
            while (i < rows.size() && !(found = read()))
                if (stop.stop_requested()) return false;
            if (!found) break;
            if (row.integer(0) != id) {
                --i;
                break;
            }
        }
    }
    return !stop.stop_requested();
}

SpatialCandidateScan FeatureStore::visitSpatialCandidates(FeatureQueryExtent extent, std::string_view type,
    const std::optional<SpatialQueryCursor>& cursor, std::size_t candidateLimit,
    const std::function<void(const IndexedFeature&)>& coverageVisitor,
    const std::function<bool(const IndexedFeature&)>& visitor, std::stop_token stop,
    std::span<const FeatureQueryExtent> boxes) const {
    if (!validExtent(extent) || !std::ranges::all_of(boxes, validExtent))
        throw std::invalid_argument("Invalid navigation query extent");
    if (candidateLimit == 0) throw std::invalid_argument("A spatial candidate limit must be positive");
    if (stop.stop_requested()) return {.next = {}, .cancelled = true};
    std::array bounds{extent.west, extent.south, extent.east, extent.north};
    for (auto& coordinate : bounds) {
        if (coordinate == 0) coordinate = 0.0; // Both signs of zero describe the same extent.
    }
    Xxh64 hash;
    hash.add(bounds.data(), bounds.size() * sizeof(bounds.front()));
    if (!type.empty()) hash.add(type.data(), type.size());
    const auto windows = windowList(boxes);
    if (!windows.empty()) hash.add(windows.data(), windows.size());
    const auto scope = hash.value();
    if (cursor && cursor->candidateScope != scope) {
        return {.next = {}, .cursorScopeMismatch = true};
    }
    std::vector<Impl*> parts;
    if (shards_.empty()) parts.push_back(impl_.get());
    for (const auto& shard : shards_) parts.push_back(shard->impl_.get());
    std::vector<std::unique_lock<std::mutex>> locks;
    for (auto* part : parts) locks.emplace_back(part->mutex);
    SpatialCandidateScan result;
    try {
        const auto version = [&] {
            SpatialQueryCursor state{impl_->connectionId, 0, 0, 0, 0, scope};
            for (auto* part : parts) {
                const auto rev = part->revision();
                state.databaseRevision += rev.data;
                state.inventoryRevision += rev.inventory;
                state.writes += rev.writes;
            }
            return state;
        };
        const auto sameCatalogue = [](const SpatialQueryCursor& a, const SpatialQueryCursor& b) {
            return a.connection == b.connection && a.databaseRevision == b.databaseRevision &&
                a.inventoryRevision == b.inventoryRevision && a.writes == b.writes;
        };
        // Compare revisions bracketing the acquisition of both snapshots. A
        // commit between BEGIN's first reads and data_version must not stamp
        // the old inventory rows with a cursor for the new inventory.
        auto before = version();
        std::vector<ActiveRead> reads;
        auto state = before;
        for (int attempt = 0; ; ++attempt) {
            for (auto* part : parts) reads.emplace_back(part->beginVisibleRead(stop));
            if (stop.stop_requested()) return {.next = {}, .cancelled = true};
            state = version();
            if (sameCatalogue(before, state)) break;
            if (cursor || attempt == 1) return {.next = {}, .catalogueChanged = true};
            reads.clear();
            before = version();
        }
        if (cursor) {
            if (!sameCatalogue(*cursor, state)) return {.next = {}, .catalogueChanged = true};
            if (cursor->shard >= parts.size()) return {.next = {}, .cursorScopeMismatch = true};
            state.shard = cursor->shard;
            state.after = cursor->after;
        }

        const auto scan = [&](Impl& part, std::string_view selectedType, std::int64_t after,
                              bool coverageOnly, std::size_t& count, const auto& consume) {
            auto* db = part.database.get();
            const sqlite::Progress progress(db, 512, stop);
            const FeatureSearch query{{}, std::string(selectedType), extent};
            const auto classes = coverageOnly
                ? " AND (f.source_type = ?8 OR f.type = ?9)"
                // Filter before LIMIT so inspection-only contours and areas
                // cannot exhaust the navigation candidate or cursor budget.
                : " AND NOT (f.conversion = ?8 AND f.source_type IN (?9, ?11))";
            // Parallel preparation assigns row IDs in completion order. Use the
            // cursor's row ID only to recover the last accepted key in this
            // snapshot. The dataset identity and ordinal uniquely order ties.
            // Sort just the keys and one lookahead row. Fetch geometry only
            // when visiting a candidate, even for a broad geographic query.
            const Statement keys(db, "SELECT f.id" + matching(query, {}, true, true, !windows.empty()) + classes + R"sql(
                AND (?7 = 0 OR (d.cell, d.source, d.member, d.fingerprint, f.ordinal) > (
                    SELECT p.cell, p.source, p.member, p.fingerprint, r.ordinal
                    FROM dataset_record r JOIN dataset p ON p.id = r.dataset_id WHERE r.id = ?7
                ))
                ORDER BY d.cell, d.source, d.member, d.fingerprint, f.ordinal LIMIT ?10
            )sql", &part.statements);
            bindQuery(keys, query);
            if (!windows.empty()) keys.bind(12, windows);
            keys.bind(7, static_cast<sqlite3_int64>(after));
            if (coverageOnly) {
                keys.bindSymbol(8, "M_COVR");
                keys.bindSymbol(9, "DataCoverage");
            } else {
                keys.bindSymbol(8, Conversion::modeledDepth);
                keys.bindSymbol(9, "osea:DepthArea");
                keys.bindSymbol(11, "osea:DepthContour");
            }
            constexpr auto maxRows = std::numeric_limits<sqlite3_int64>::max();
            keys.bind(10, static_cast<sqlite3_int64>(std::min<std::uint64_t>(candidateLimit, maxRows - 1) + 1));
            const Statement rows(db, "SELECT " + std::string(summaries) + ", f.ordinal, f.geometry, f.wkb_bytes, " +
                std::string(derivedOwner) + ", f.dataset_id" + std::string(features) + " WHERE f.id = ?1",
                &part.statements);

            // Keys are ordered by dataset. Keep one lazy reader for the current
            // run, strictly inside this shard's visible read transaction.
            // DatasetSnapshot borrows the source and member strings.
            const StoredForms::EdgeScope edges(part.forms);
            DatasetVersionRef active;
            std::optional<DatasetSnapshot> snapshot;
            std::optional<StoredDatasetMetadata> metadata;
            std::optional<RecordLookup> lookup;
            while (keys.row()) {
                if (stop.stop_requested()) {
                    result.cancelled = true;
                    return;
                }
                if (count == candidateLimit) {
                    if (coverageOnly) result.coverageCandidateLimit = true;
                    else {
                        result.candidateLimit = true;
                        result.next = state;
                    }
                    return;
                }
                if (++count % 256 == 0) std::this_thread::yield();
                const auto rowId = keys.integer(0);
                rows.bind(1, rowId);
                if (!rows.row()) invalidModel();
                serde::Buffer decoded;
                auto geometry = rows.bytes(13);
                if (!rows.null(14)) {
                    decoded = part.forms.geometry(rows, 13, 14, 15, 16, 12);
                    geometry = decoded;
                }
                IndexedFeature candidate{summary(rows), geometry, {}, {}};
                const auto select = [&] {
                    const auto dataset = rows.integer(16);
                    if (!lookup || snapshot->id() != dataset) {
                        lookup.reset();
                        snapshot.reset();
                        const auto& key = candidate.summary;
                        active = {key.source, key.member, key.fingerprint};
                        snapshot.emplace(db, part.statements, active.source, active.member, active.fingerprint);
                        if (!snapshot->available() || snapshot->id() != dataset) invalidModel();
                        metadata = snapshot->summary();
                        lookup.emplace(db, *snapshot, part.forms);
                    }
                };
                candidate.attributes = [&] {
                    select();
                    return lookup->record(rows.integer(12), false, false);
                };
                candidate.details = [&] {
                    select();
                    IndexedFeatureDetails details{*metadata, {}, {}};
                    details.record = lookup->record(rows.integer(12), true, false);
                    details.record.geometry.assign(geometry.begin(), geometry.end());
                    details.links.reserve(details.record.links.size());
                    for (const auto& link : details.record.links) {
                        details.links.push_back(lookup->resolveLink(link));
                    }
                    return details;
                };
                if (!consume(candidate)) {
                    result.next = state;
                    return;
                }
                if (!coverageOnly) state.after = rowId;
                rows.reset();
            }
        };
        // Finish all coverage before the first object. Row IDs are local
        // to a file, so resume with both the shard and its keyset cursor.
        std::size_t coverage{}, candidates{};
        for (auto* part : parts) {
            scan(*part, {}, 0, true, coverage, [&](const IndexedFeature& candidate) {
                coverageVisitor(candidate);
                return true;
            });
            if (result.cancelled || result.coverageCandidateLimit) break;
        }
        while (!result.cancelled && state.shard < parts.size()) {
            scan(*parts[state.shard], type, state.after, false, candidates, visitor);
            if (result.next) break;
            ++state.shard;
            state.after = 0;
        }
    } catch (const std::runtime_error&) {
        if (!stop.stop_requested()) throw;
        result.cancelled = true;
    }
    if (stop.stop_requested()) result.cancelled = true;
    if (result.cancelled) result.next.reset();
    return result;
}

} // namespace chart
