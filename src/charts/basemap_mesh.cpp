/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "platform/files.hpp"
#include "charts/basemap_mesh.hpp"
#include "charts/pack_roots.hpp"
#include <cstddef>

#include "charts/cache.hpp"
#include "scheduler/resource_manager.hpp"
#include "scheduler/worker_pool.hpp"
#include "third_party/mapbox/earcut.hpp"
#include "cache/cache_file.hpp"
#include "cache/cache_lock.hpp"
#include "util/gdal_registration.hpp"
#include "util/xxhash64.hpp"
#include "util/zstd_codec.hpp"

#include <gdal_priv.h>
#include <geos_c.h>
#include <ogrsf_frmts.h>
#include "sqlite/sqlite.hpp"
#include <zstd.h>

#include <fcntl.h>
#include <sys/stat.h>
#ifndef _WIN32
#include <unistd.h>
#endif

#include <array>
#include <bit>
#include <cerrno>
#include <cstring>
#include <deque>
#include <list>
#include <map>
#include <mutex>
#include <numbers>
#include <span>
#include <stdexcept>
#include <system_error>
#include <thread>
#include <unordered_set>

namespace chart {
namespace {

namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;
constexpr std::array levels{BasemapResolution::low, BasemapResolution::medium,
                            BasemapResolution::high, BasemapResolution::full};
constexpr std::array names{"low", "medium", "high", "full"};
constexpr std::array steps{5.0, 2.0, 1.0, 0.25};
constexpr std::array quanta{0.5, 0.25, 0.125, 0.0625};
constexpr int legacyMeshFormat = 2;
constexpr int halfDegreeFullFormat = 3;
constexpr int applicationId = 0x42424D50; // BBMP
constexpr std::size_t maxFrameVertices = 49'152; // 1.5 MiB expanded
constexpr std::size_t maxPageVertices = 65'535; // 2 MiB expanded
constexpr std::size_t maxBatchPageVertices = 1'048'575;
constexpr std::size_t halfDegreeMaximumRecordBytes = 4U << 20;
constexpr std::uint32_t subdivisionLimit = 1U << 14;
constexpr std::size_t sourceBatchBytes = 192U << 10;
constexpr std::size_t sqliteReadCache = 512U << 10;
constexpr std::size_t sqliteWriteCache = 4U << 20;

static_assert(std::endian::native == std::endian::little);

struct Position {
    std::int32_t x, y;

    bool operator==(const Position&) const = default;
};
static_assert(sizeof(Position) == 8 && alignof(Position) == 4);
static_assert(offsetof(Position, x) == 0 && offsetof(Position, y) == 4);

class GridDensity : public ResourcePressure {
public:
    using ResourcePressure::ResourcePressure;
};

void checkStop(std::stop_token stop) {
    if (stop.stop_requested()) throw std::runtime_error("Basemap operation cancelled");
}

std::size_t levelIndex(BasemapResolution resolution) {
    const auto index = static_cast<std::size_t>(resolution);
    if (index >= levels.size()) throw std::invalid_argument("Invalid basemap resolution");
    return index;
}

std::string immutableSqliteUri(const fs::path& file) {
    constexpr char hex[] = "0123456789ABCDEF";
    auto uri = std::string("file:");
    const auto absolute = fs::absolute(file);
    for (const unsigned char ch : absolute.generic_u8string()) {
        if ((ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') ||
            ch == '/' || ch == '-' || ch == '_' || ch == '.' || ch == '~') {
            uri.push_back(static_cast<char>(ch));
        } else {
            uri.push_back('%');
            uri.push_back(hex[ch >> 4]);
            uri.push_back(hex[ch & 15]);
        }
    }
    return uri + "?immutable=1";
}

class Database {
public:
    Database(const fs::path& file, int flags)
        : db_(sqlite::open((flags & SQLITE_OPEN_URI ? immutableSqliteUri(file) : file.generic_string()).c_str(),
                           flags, "Open basemap mesh database")) {}
    sqlite3* get() const { return db_.get(); }
    void exec(const char* sql) const { sqlite::execute(get(), sql); }
private:
    sqlite::Connection db_;
};

class Query : public sqlite::Statement {
public:
    Query(const Database& db, const char* sql) : Statement(db.get(), sql) {}
    bool next() const { return row(); }
    void execute() const { run(); }
    sqlite3_int64 number(int n) const { return integer(n); }
    std::string text(int n) const {
        const auto v = textView(n);
        if (v.size() > 8192) throw std::runtime_error("Invalid basemap metadata text length");
        return std::string(v);
    }
};

class Grid {
public:
    Grid(BasemapResolution level, int format)
        : resolution(level), formatVersion(format),
          degrees(format == halfDegreeFullFormat ? 0.5 : steps[levelIndex(level)]),
          quantum(quanta[levelIndex(level)]),
          width(static_cast<int>(360 / degrees)), height(static_cast<int>(180 / degrees)) {}

    [[nodiscard]] int x(double longitude) const {
        return std::clamp(static_cast<int>(std::floor((longitude + 180) / degrees)), 0, width - 1);
    }

    [[nodiscard]] int y(double latitude) const {
        return std::clamp(static_cast<int>(std::floor((latitude + 90) / degrees)), 0, height - 1);
    }

    [[nodiscard]] int id(int x, int y) const { return y * width + x; }

    [[nodiscard]] sqlite3_int64 id(const BasemapPage& page) const {
        return static_cast<sqlite3_int64>(id(page.x, page.y)) * subdivisionLimit + page.subdivision;
    }

    [[nodiscard]] Bounds geographic(int x, int y, int east, int north) const {
        return {x * degrees - 180, std::max(-maximumLatitude, y * degrees - 90),
                (east + 1) * degrees - 180, std::min(maximumLatitude, (north + 1) * degrees - 90)};
    }

    [[nodiscard]] Point project(double longitude, double latitude) const {
        const auto point = mercator(longitude, latitude);
        // Grid and feature vertices use the same binary metre grid. Offset
        // floats then retain common edge coordinates across tile origins.
        const auto x = std::abs(longitude) == 180
            ? std::copysign(std::ceil(std::abs(point.x) / quantum) * quantum, longitude)
            : std::round(point.x / quantum) * quantum;
        return {x, std::round(point.y / quantum) * quantum};
    }

    [[nodiscard]] BasemapPage page(int x, int y) const {
        const auto geo = geographic(x, y, x, y);
        Bounds projected;
        if (geo.valid()) {
            projected.include(project(geo.west, geo.south));
            projected.include(project(geo.east, geo.north));
        }
        return {resolution, x, y, projected};
    }

    [[nodiscard]] BasemapPage child(BasemapPage parent, unsigned quadrant) const {
        const auto center = origin(parent.bounds);
        if ((quadrant & 1) == 0) parent.bounds.east = center.x;
        else parent.bounds.west = center.x;
        if ((quadrant & 2) == 0) parent.bounds.north = center.y;
        else parent.bounds.south = center.y;
        parent.subdivision = parent.subdivision * 4 + quadrant;
        return parent;
    }

    [[nodiscard]] BasemapPage page(int x, int y, std::uint32_t subdivision) const {
        auto result = page(x, y);
        if (!subdivision || subdivision >= subdivisionLimit) return {};
        const auto bits = std::bit_width(subdivision) - 1;
        if (bits % 2) return {};
        for (unsigned remaining = bits; remaining != 0; remaining -= 2) {
            result = child(result, (subdivision >> (remaining - 2)) & 3U);
        }
        return result;
    }

    [[nodiscard]] Point origin(Bounds bounds) const {
        const auto center = bounds.center();
        return {std::round(center.x / quantum) * quantum, std::round(center.y / quantum) * quantum};
    }

    [[nodiscard]] Position position(Point projected, Point origin) const {
        return {static_cast<std::int32_t>(std::llround((projected.x - origin.x) / quantum)),
                static_cast<std::int32_t>(std::llround((projected.y - origin.y) / quantum))};
    }

    [[nodiscard]] static double latitude(double projected) {
        constexpr auto degreesPerRadian = 180 / std::numbers::pi;
        constexpr auto halfWorld = worldWidth / 2;
        return std::atan(std::sinh(std::clamp(projected, -halfWorld, halfWorld) /
                                 (metersPerDegree * degreesPerRadian))) * degreesPerRadian;
    }

    BasemapResolution resolution;
    int formatVersion;
    double degrees, quantum;
    int width, height;
};

struct GeometryDelete {
    GEOSContextHandle_t context{};
    void operator()(GEOSGeometry* ptr) const { GEOSGeom_destroy_r(context, ptr); }
};
using Geometry = std::unique_ptr<GEOSGeometry, GeometryDelete>;
using GeometryBytes = std::vector<std::uint8_t>;
struct GeometryPart {
    GeometryBytes bytes;
    bool geographicWrap{}; // A local import may cross the date line in one ring.
};

struct PackedPage {
    Bounds bounds;
    Point origin;
    std::vector<Position> vertices;
};

struct GeometryBatch {
    ResourceReservation charge;
    std::map<int, PackedPage> pages;
    std::chrono::nanoseconds clipping{}, triangulation{};

    void releaseWorkspace() {
        std::erase_if(pages, [](const auto& entry) { return entry.second.vertices.empty(); });
        // The queued result keeps its map nodes and vector allocations. The
        // builder and source capture have already released their workspace.
        constexpr auto mapNodeBytes = sizeof(decltype(pages)::value_type) + 4 * sizeof(void*);
        auto bytes = sizeof(GeometryBatch) + pages.size() * mapNodeBytes;
        for (const auto& [id, page] : pages) bytes += page.vertices.capacity() * sizeof(Position);
        charge.shrink(bytes);
    }
};

template <typename Work>
void timeWork(std::chrono::nanoseconds& elapsed, Work&& work) {
    const auto start = Clock::now();
    work();
    elapsed += Clock::now() - start;
}

class MeshBuilder {
public:
    MeshBuilder(Grid grid, std::stop_token stop, ResourceReservation charge)
        : grid_(grid), stop_(stop), output_{std::move(charge), {}, {}, {}} {
        if (!context_) throw std::runtime_error("Cannot initialize basemap geometry");
    }

    [[nodiscard]] GeometryBatch build(const std::vector<GeometryPart>& source) {
        for (const auto& part : source) {
            checkStop(stop_);
            auto shape = geometry(GEOSGeomFromWKB_buf_r(context_.get(), part.bytes.data(), part.bytes.size()));
            if (!shape) throw std::runtime_error("Cannot read basemap polygon geometry");
            ingest(shape.get(), part.geographicWrap);
        }
        return std::move(output_);
    }

private:
    [[nodiscard]] Geometry geometry(GEOSGeometry* value) const {
        return Geometry(value, GeometryDelete{context_.get()});
    }

    [[nodiscard]] Bounds envelope(const GEOSGeometry* shape) const {
        Bounds bounds;
        const auto ctx = context_.get();
        if (!GEOSGeom_getExtent_r(ctx, shape, &bounds.west, &bounds.south, &bounds.east, &bounds.north) ||
            !bounds.valid()) throw std::runtime_error("Invalid basemap geographic bounds");
        return bounds;
    }

    [[nodiscard]] Geometry normalizeRing(const GEOSGeometry* source, double anchor) const {
        const auto ctx = context_.get();
        const auto* vertices = GEOSGeom_getCoordSeq_r(ctx, source);
        unsigned size{};
        if (!vertices || !GEOSCoordSeq_getSize_r(ctx, vertices, &size) || size < 4) {
            throw std::runtime_error("Invalid basemap polygon ring");
        }
        const auto release = [ctx](GEOSCoordSequence* seq) { GEOSCoordSeq_destroy_r(ctx, seq); };
        std::unique_ptr<GEOSCoordSequence, decltype(release)> result(GEOSCoordSeq_create_r(ctx, size, 2), release);
        if (!result) throw std::runtime_error("Cannot normalize basemap ring longitude");
        double previous = anchor;
        for (unsigned i = 0; i < size; ++i) {
            double x{}, y{};
            if (!GEOSCoordSeq_getXY_r(ctx, vertices, i, &x, &y)) {
                throw std::runtime_error("Cannot read basemap ring longitude");
            }
            if (std::isfinite(previous)) x += 360 * std::round((previous - x) / 360);
            previous = x;
            if (!GEOSCoordSeq_setXY_r(ctx, result.get(), i, x, y)) {
                throw std::runtime_error("Cannot shift basemap ring longitude");
            }
        }
        return geometry(GEOSGeom_createLinearRing_r(ctx, result.release()));
    }

    [[nodiscard]] Geometry normalizePolygon(const GEOSGeometry* source) const {
        const auto ctx = context_.get();
        auto shell = normalizeRing(GEOSGetExteriorRing_r(ctx, source), std::numeric_limits<double>::quiet_NaN());
        if (!shell) throw std::runtime_error("Cannot normalize basemap polygon shell");
        const auto center = envelope(shell.get()).center().x;
        std::vector<Geometry> owned;
        std::vector<GEOSGeometry*> holes;
        for (int i = 0, size = GEOSGetNumInteriorRings_r(ctx, source); i < size; ++i) {
            auto hole = normalizeRing(GEOSGetInteriorRingN_r(ctx, source, i), center);
            if (!hole) throw std::runtime_error("Cannot normalize basemap polygon hole");
            holes.push_back(hole.get());
            owned.push_back(std::move(hole));
        }
        for (auto& ring : owned) ring.release();
        return geometry(GEOSGeom_createPolygon_r(ctx, shell.release(), holes.data(), holes.size()));
    }

    [[nodiscard]] bool hasDateLineEdge(const GEOSGeometry* polygon) const {
        const auto ctx = context_.get();
        const auto* ring = GEOSGetExteriorRing_r(ctx, polygon);
        const auto* vertices = ring ? GEOSGeom_getCoordSeq_r(ctx, ring) : nullptr;
        unsigned size{};
        if (!vertices || !GEOSCoordSeq_getSize_r(ctx, vertices, &size) || size < 4) {
            throw std::runtime_error("Invalid basemap polygon ring");
        }
        double previous{};
        for (unsigned i = 0; i < size; ++i) {
            double x{};
            if (!GEOSCoordSeq_getX_r(ctx, vertices, i, &x)) {
                throw std::runtime_error("Cannot read basemap ring longitude");
            }
            const auto gap = std::abs(x - previous);
            // The two literal world edges can be part of a pre-cut polar
            // polygon. Their 360° segment does not identify a crossing.
            if (i && gap > 180 && gap < 360) return true;
            previous = x;
        }
        return false;
    }

    void ingest(const GEOSGeometry* shape, bool geographicWrap, unsigned depth = 0) {
        if (depth > 16) throw std::runtime_error("Too many nested basemap geometry collections");
        const auto ctx = context_.get();
        const auto empty = GEOSisEmpty_r(ctx, shape);
        if (empty == 1) return;
        if (empty != 0) throw std::runtime_error("Cannot inspect basemap polygon");
        const auto type = GEOSGeomTypeId_r(ctx, shape);
        if (type == GEOS_MULTIPOLYGON || type == GEOS_GEOMETRYCOLLECTION) {
            for (int i = 0, count = GEOSGetNumGeometries_r(ctx, shape); i < count; ++i) {
                ingest(GEOSGetGeometryN_r(ctx, shape, i), geographicWrap, depth + 1);
            }
            return;
        }
        if (type != GEOS_POLYGON) return; // Collapsed line/point output from GEOSMakeValid.
        auto bounds = envelope(shape);
        if (bounds.west < -181 || bounds.east > 181 || bounds.south < -91 || bounds.north > 91) {
            throw std::runtime_error("Basemap source polygon is outside WGS 84 longitude/latitude bounds");
        }
        // Official OpenCPN partitions are already cut at the date line. Only
        // private imports explicitly declaring wrap can use shortest edges.
        auto normalized = geometry(nullptr);
        if (geographicWrap && bounds.west < 0 && bounds.east > 0 && bounds.west >= -180 && bounds.east <= 180 &&
            hasDateLineEdge(shape)) {
            normalized = normalizePolygon(shape);
            if (!normalized) throw std::runtime_error("Cannot normalize basemap polygon across the date line");
            shape = normalized.get();
            bounds = envelope(shape);
        }
        const auto valid = GEOSisValid_r(ctx, shape);
        if (valid != 1) {
            auto repaired = geometry(valid == 0 ? GEOSMakeValid_r(ctx, shape) : nullptr);
            if (!repaired) throw std::runtime_error("Cannot repair basemap polygon topology");
            // Polygons repaired after longitude normalization may already be
            // outside the conventional longitude range.
            distributeParts(repaired.get());
            return;
        }
        distribute(shape, bounds);
    }

    void distributeParts(const GEOSGeometry* shape, unsigned depth = 0) {
        if (depth > 16) throw std::runtime_error("Too many nested repaired basemap geometry collections");
        const auto ctx = context_.get();
        if (GEOSisEmpty_r(ctx, shape) == 1) return;
        switch (GEOSGeomTypeId_r(ctx, shape)) {
        case GEOS_POLYGON: distribute(shape, envelope(shape)); return;
        case GEOS_MULTIPOLYGON:
        case GEOS_GEOMETRYCOLLECTION:
            for (int i = 0, count = GEOSGetNumGeometries_r(ctx, shape); i < count; ++i) {
                distributeParts(GEOSGetGeometryN_r(ctx, shape, i), depth + 1);
            }
            return;
        default: return;
        }
    }

    void distribute(const GEOSGeometry* shape, Bounds bounds) {
        // The overlapping OpenCPN seams can extend a few millidegrees past
        // 180. Wrap both that fringe and imported unwrapped polygons.
        for (const auto shift : {0, -360, 360}) {
            const Bounds moved{bounds.west + shift, bounds.south, bounds.east + shift, bounds.north};
            if (moved.east <= -180 || moved.west >= 180 || moved.north <= -maximumLatitude ||
                moved.south >= maximumLatitude) continue;
            const auto west = grid_.x(std::clamp(moved.west, -180.0, 180.0));
            const auto east = grid_.x(std::clamp(std::nextafter(moved.east, moved.west), -180.0, 180.0));
            const auto south = grid_.y(std::clamp(moved.south, -maximumLatitude, maximumLatitude));
            const auto north = grid_.y(std::clamp(std::nextafter(moved.north, moved.south),
                                                  -maximumLatitude, maximumLatitude));
            if (shift == 0) {
                divide(shape, moved, west, south, east, north);
            } else {
                int delta = shift;
                auto shifted = geometry(GEOSGeom_transformXY_r(context_.get(), shape, [](double* x, double*, void* d) {
                    *x += *static_cast<int*>(d);
                    return 1;
                }, &delta));
                if (!shifted) throw std::runtime_error("Cannot wrap a basemap polygon across the date line");
                divide(shifted.get(), moved, west, south, east, north);
            }
        }
    }

    [[nodiscard]] Geometry clip(const GEOSGeometry* shape, Bounds bounds) {
        auto clipped = geometry(nullptr);
        const auto ctx = context_.get();
        timeWork(output_.clipping, [&] {
            clipped = geometry(GEOSClipByRect_r(ctx, shape, bounds.west, bounds.south, bounds.east, bounds.north));
            if (clipped && (GEOSisEmpty_r(ctx, clipped.get()) == 1 || GEOSisValid_r(ctx, clipped.get()) == 1)) return;
            auto rectangle = geometry(GEOSGeom_createRectangle_r(ctx, bounds.west, bounds.south, bounds.east,
                                                                 bounds.north));
            clipped = geometry(rectangle ? GEOSIntersection_r(ctx, shape, rectangle.get()) : nullptr);
        });
        if (!clipped) throw std::runtime_error("Cannot clip a basemap polygon to a mesh partition");
        return clipped;
    }

    void divide(const GEOSGeometry* shape, Bounds envelope, int west, int south, int east, int north) {
        checkStop(stop_);
        if (west > east || south > north) return;
        const auto region = grid_.geographic(west, south, east, north);
        if (!region.valid() || !region.intersects(envelope)) return;
        if (!region.contains(envelope)) {
            auto clipped = clip(shape, region);
            if (GEOSisEmpty_r(context_.get(), clipped.get()) == 1) return;
            divideContained(clipped.get(), this->envelope(clipped.get()), west, south, east, north);
        } else {
            divideContained(shape, envelope, west, south, east, north);
        }
    }

    void divideContained(const GEOSGeometry* shape, Bounds envelope, int west, int south, int east, int north) {
        if (west == east && south == north) {
            auto [iter, inserted] = output_.pages.try_emplace(grid_.id(west, south));
            auto& page = iter->second;
            if (inserted) {
                page.bounds = grid_.page(west, south).bounds;
                page.origin = grid_.origin(page.bounds);
            }
            timeWork(output_.triangulation, [&] { triangulate(shape, page); });
            return;
        }
        if (east - west >= north - south) {
            const int middle = (west + east) / 2;
            divide(shape, envelope, west, south, middle, north);
            divide(shape, envelope, middle + 1, south, east, north);
        } else {
            const int middle = (south + north) / 2;
            divide(shape, envelope, west, south, east, middle);
            divide(shape, envelope, west, middle + 1, east, north);
        }
    }

    using Coordinate = std::array<double, 2>;
    using Index = std::uint32_t;
    using ProjectedCoordinate = std::array<std::int32_t, 2>;

    [[nodiscard]] Position project(const Coordinate& point, const PackedPage& page) const {
        auto world = grid_.project(point[0], point[1]);
        world.x = std::clamp(world.x, page.bounds.west, page.bounds.east);
        world.y = std::clamp(world.y, page.bounds.south, page.bounds.north);
        return grid_.position(world, page.origin);
    }

    [[nodiscard]] static std::int64_t area(Position p, Position q, Position r) {
        const auto qx = static_cast<std::int64_t>(q.x) - p.x;
        const auto qy = static_cast<std::int64_t>(q.y) - p.y;
        const auto rx = static_cast<std::int64_t>(r.x) - p.x;
        const auto ry = static_cast<std::int64_t>(r.y) - p.y;
        return qx * ry - qy * rx;
    }

    void triangle(Position p, Position q, Position r, PackedPage& page) {
        if (!area(p, q, r)) return;
        auto& vertices = page.vertices;
        if (vertices.size() > maxBatchPageVertices - 3) {
            throw GridDensity("Basemap partition exceeds the preparation vertex limit");
        }
        if (output_.charge.bytes() && (emitted_ + 3) > output_.charge.bytes() / (sizeof(Position) * 4)) {
            throw ResourcePressure("Basemap triangulation output exceeded its preparation reservation");
        }
        vertices.insert(vertices.end(), {p, q, r});
        emitted_ += 3;
    }

    [[nodiscard]] int orientation(const Coordinate& a, const Coordinate& b, const Coordinate& c) const {
        return GEOSOrientationIndex_r(context_.get(), a[0], a[1], b[0], b[1], c[0], c[1]);
    }

    void addEdge(Index from, Index to) {
        const auto [lo, hi] = std::minmax(from, to);
        edges_.push_back((static_cast<std::uint64_t>(lo) << 33) | (static_cast<std::uint64_t>(hi) << 1) |
                         static_cast<std::uint64_t>(from < to));
    }

    [[nodiscard]] static Position position(ProjectedCoordinate point) {
        return {point[0], point[1]};
    }

    [[nodiscard]] static bool between(ProjectedCoordinate a, ProjectedCoordinate p, ProjectedCoordinate b) {
        return p[0] >= std::min(a[0], b[0]) && p[0] <= std::max(a[0], b[0]) &&
               p[1] >= std::min(a[1], b[1]) && p[1] <= std::max(a[1], b[1]) &&
               !area(position(a), position(p), position(b));
    }

    bool appendRing(const GEOSGeometry* ring, bool shell, const PackedPage& page) {
        const auto ctx = context_.get();
        const auto* seq = ring ? GEOSGeom_getCoordSeq_r(ctx, ring) : nullptr;
        unsigned size{};
        char ccw{};
        if (!seq || !GEOSCoordSeq_getSize_r(ctx, seq, &size) || size < 4 ||
            !GEOSCoordSeq_isCCW_r(ctx, seq, &ccw)) return false;
        // Triangulate the actual fixed-point surface used by the renderer.
        // Consecutive duplicates and points exactly between their neighbours
        // on a projected line leave the domain and its clipped seams intact.
        const auto start = static_cast<Index>(coordinates_.size());
        for (unsigned i = 0; i < size - 1; ++i) {
            if (i % 4096 == 0) checkStop(stop_);
            Coordinate point{};
            if (!GEOSCoordSeq_getXY_r(ctx, seq, i, &point[0], &point[1])) return false;
            const auto [x, y] = project(point, page);
            const ProjectedCoordinate projected{x, y};
            if (coordinates_.size() > start && coordinates_.back() == projected) continue;
            while (coordinates_.size() > start + 1 &&
                   between(coordinates_[coordinates_.size() - 2], coordinates_.back(), projected)) {
                coordinates_.pop_back();
            }
            coordinates_.push_back(projected);
        }
        if (coordinates_.size() > start && coordinates_[start] == coordinates_.back()) coordinates_.pop_back();
        const auto remaining = static_cast<Index>(coordinates_.size()) - start;
        if (remaining < 3) {
            coordinates_.resize(start);
            return !shell;
        }
        for (Index i = 0; i < remaining; ++i) {
            const auto from = start + i;
            const auto to = i + 1 == remaining ? start : from + 1;
            // Subtract the source's domain boundary from the triangle edges.
            if ((ccw != 0) == shell) addEdge(to, from);
            else addEdge(from, to);
        }
        rings_.emplace_back(std::span{coordinates_}.subspan(start, remaining));
        return true;
    }

    bool triangulateCertified(const GEOSGeometry* shape, int holes, PackedPage& page) {
        const auto ctx = context_.get();
        const auto count = GEOSGetNumCoordinates_r(ctx, shape);
        if (count <= 0 || static_cast<std::size_t>(count) > maxBatchPageVertices) return false;
        coordinates_.clear();
        coordinates_.reserve(static_cast<std::size_t>(count));
        rings_.clear();
        edges_.clear();
        if (!appendRing(GEOSGetExteriorRing_r(ctx, shape), true, page)) return false;
        for (int i = 0; i < holes; ++i) {
            if (!appendRing(GEOSGetInteriorRingN_r(ctx, shape, i), false, page)) return false;
        }
        const auto indices = mapbox::earcut<Index>(rings_);
        checkStop(stop_);
        if (indices.empty() || indices.size() % 3 != 0 ||
            indices.size() > 3 * (coordinates_.size() + 2 * (rings_.size() - 1) - 2)) return false;
        edges_.reserve(edges_.size() + indices.size());
        for (std::size_t i = 0; i < indices.size(); i += 3) {
            const auto a = indices[i], b = indices[i + 1], c = indices[i + 2];
            if (std::max({a, b, c}) >= coordinates_.size() ||
                area(position(coordinates_[a]), position(coordinates_[b]), position(coordinates_[c])) <= 0) return false;
            addEdge(a, b);
            addEdge(b, c);
            addEdge(c, a);
        }
        // Positive projected triangles cover the same domain as the rings
        // when their interior edges cancel and only the domain boundary
        // remains. GEOS is the fallback if snapping prevents that proof.
        std::ranges::sort(edges_);
        for (std::size_t i = 0; i < edges_.size();) {
            const auto edge = edges_[i] >> 1;
            int winding = 0;
            do {
                winding += (edges_[i++] & 1) ? 1 : -1;
            } while (i < edges_.size() && edges_[i] >> 1 == edge);
            if (winding) return false;
        }
        for (std::size_t i = 0; i < indices.size(); i += 3) {
            triangle(position(coordinates_[indices[i]]), position(coordinates_[indices[i + 1]]),
                     position(coordinates_[indices[i + 2]]), page);
        }
        return true;
    }

    void triangulate(const GEOSGeometry* shape, PackedPage& page, unsigned depth = 0) {
        const auto ctx = context_.get();
        if (depth > 16) throw std::runtime_error("Too many nested basemap mesh geometries");
        const auto type = GEOSGeomTypeId_r(ctx, shape);
        if (type == GEOS_MULTIPOLYGON || type == GEOS_GEOMETRYCOLLECTION) {
            const auto count = GEOSGetNumGeometries_r(ctx, shape);
            for (int i = 0; i < count; ++i) {
                if (i % 64 == 0) checkStop(stop_);
                triangulate(GEOSGetGeometryN_r(ctx, shape, i), page, depth + 1);
            }
            return;
        }
        if (type != GEOS_POLYGON || GEOSisEmpty_r(ctx, shape) == 1) return;
        const auto* ring = GEOSGetExteriorRing_r(ctx, shape);
        const auto* coordinates = ring ? GEOSGeom_getCoordSeq_r(ctx, ring) : nullptr;
        unsigned size{};
        if (!coordinates || !GEOSCoordSeq_getSize_r(ctx, coordinates, &size) || size < 4) {
            throw std::runtime_error("Invalid basemap polygon for triangulation");
        }
        const auto holes = GEOSGetNumInteriorRings_r(ctx, shape);
        if (holes == 0 && size <= 5) {
            std::array<Coordinate, 4> points{};
            for (unsigned i = 0; i < size - 1; ++i) {
                if (!GEOSCoordSeq_getXY_r(ctx, coordinates, i, &points[i][0], &points[i][1])) {
                    throw std::runtime_error("Cannot read basemap mesh vertex");
                }
            }
            const auto [a, b, c, d] = points;
            const auto direction = size == 5 ? orientation(a, b, c) : 0;
            if (size == 4 || (direction && direction == orientation(b, c, d) &&
                             direction == orientation(c, d, a) && direction == orientation(d, a, b))) {
                const auto p = project(a, page);
                const auto q = project(b, page);
                const auto r = project(c, page);
                if (size == 4) {
                    triangle(p, q, r, page);
                    return;
                }
                const auto s = project(d, page);
                if (area(p, q, r) * direction >= 0 && area(p, r, s) * direction >= 0) {
                    triangle(p, q, r, page);
                    triangle(p, r, s, page);
                    return;
                }
            }
        }
        if (holes >= 0 && triangulateCertified(shape, holes, page)) return;
        auto triangles = geometry(GEOSConstrainedDelaunayTriangulation_r(ctx, shape));
        if (!triangles || GEOSGetNumGeometries_r(ctx, triangles.get()) <= 0) {
            throw std::runtime_error("Cannot triangulate a basemap land polygon");
        }
        // GEOS returns a collection of triangular polygons.
        triangulate(triangles.get(), page, depth + 1);
    }

    const Grid grid_;
    const std::stop_token stop_;
    GeometryBatch output_;
    std::size_t emitted_{};
    std::vector<ProjectedCoordinate> coordinates_;
    std::vector<std::span<const ProjectedCoordinate>> rings_;
    std::vector<std::uint64_t> edges_;
    const std::unique_ptr<GEOSContextHandle_HS, decltype(&GEOS_finish_r)> context_{GEOS_init_r(), GEOS_finish_r};
};

struct FileMetadata {
    std::string version, fingerprint, generation;
    BasemapPreparationStats statistics;
    bool wrapAntimeridian{};
    int formatVersion{};
};

FileMetadata readMetadata(const Database& db, BasemapResolution level, std::uintmax_t fileBytes) {
    Query format(db, "PRAGMA user_version");
    Query identifier(db, "PRAGMA application_id");
    if (!format.next() || !identifier.next() || identifier.number(0) != applicationId) {
        throw std::runtime_error("Unsupported basemap mesh format");
    }
    const auto versionNumber = format.number(0);
    if (versionNumber != legacyMeshFormat &&
        (versionNumber != halfDegreeFullFormat || level != BasemapResolution::full)) {
        throw std::runtime_error("Unsupported basemap mesh format");
    }

    Query data(db,
        "SELECT resolution, version, fingerprint, generation, pages, frames, vertices, peak_work,"
        " elapsed, source_time, clip_time, triangle_time, zstd_time, write_time, crs, attribution, license"
        " FROM metadata WHERE rowid=1");
    if (!data.next() || data.number(0) != 1 + static_cast<int>(level) || data.text(14) != "EPSG:4326" ||
        data.text(15).empty() || data.text(16).empty()) {
        throw std::runtime_error("Missing basemap mesh metadata");
    }
    auto version = data.text(1);
    auto fingerprint = data.text(2);
    auto generation = data.text(3);
    if (version.empty() || fingerprint.empty() || generation.empty()) {
        throw std::runtime_error("Missing basemap source identity");
    }
    bool wrapAntimeridian{};
    Query hasPolicy(db, "SELECT 1 FROM sqlite_schema WHERE name='geometry_options' AND type='table'");
    if (hasPolicy.next()) {
        Query policy(db, "SELECT wrap_antimeridian FROM geometry_options WHERE rowid=1");
        if (!policy.next() || (policy.number(0) != 0 && policy.number(0) != 1)) {
            throw std::runtime_error("Invalid basemap geometry policy");
        }
        wrapAntimeridian = policy.number(0) != 0;
    } else if (version.starts_with("local-")) {
        // The initial draft implicitly unwrapped local polygons. The official
        // pre-cut OpenCPN datasets were unaffected and can still be reused.
        throw std::runtime_error("Reprepare imported basemap with its explicit antimeridian policy");
    }
    for (int field = 4; field <= 13; ++field) {
        if (data.number(field) < 0) throw std::runtime_error("Invalid basemap mesh statistics");
    }
    BasemapPreparationStats statistics{
        true, fileBytes, static_cast<std::size_t>(data.number(4)), static_cast<std::size_t>(data.number(5)),
        static_cast<std::size_t>(data.number(6)), static_cast<std::size_t>(data.number(7)),
        std::chrono::nanoseconds(data.number(8)), std::chrono::nanoseconds(data.number(9)),
        std::chrono::nanoseconds(data.number(10)), std::chrono::nanoseconds(data.number(11)),
        std::chrono::nanoseconds(data.number(12)), std::chrono::nanoseconds(data.number(13))
    };
    return {std::move(version), std::move(fingerprint), std::move(generation), statistics, wrapAntimeridian,
            static_cast<int>(versionNumber)};
}

sqlite3_int64 frameChecksum(sqlite3_int64 id, std::int64_t ordinal, std::size_t vertices,
                            std::span<const std::uint8_t> payload) {
    const auto tile = static_cast<std::int64_t>(id);
    const auto count = static_cast<std::uint64_t>(vertices);
    Xxh64 checksum;
    checksum.add(&tile, sizeof(tile));
    checksum.add(&ordinal, sizeof(ordinal));
    checksum.add(&count, sizeof(count));
    checksum.add(payload.data(), payload.size());
    return std::bit_cast<sqlite3_int64>(checksum.value());
}

void synchronize(const fs::path& path, int flags) {
    const auto descriptor = chart::platform::open(path, flags | O_RDONLY | O_CLOEXEC);
    if (descriptor < 0) throw std::system_error(errno, std::generic_category(), "Open basemap mesh for sync");
    int result;
    do {
        result = chart::platform::fsync(descriptor);
    } while (result != 0 && errno == EINTR);
    const auto error = errno;
    chart::platform::close(descriptor);
    if (result != 0) throw std::system_error(error, std::generic_category(), "Sync basemap mesh publication");
}

class MeshWriter {
public:
    MeshWriter(const fs::path& file, Grid grid, const ResourceManager& resources, std::stop_token stop)
        : db_(file, SQLITE_OPEN_READWRITE | SQLITE_OPEN_PRIVATECACHE), stop_(stop), parent_(file.parent_path()),
          grid_(grid), resources_(resources) {
        checkDiskSpace(0);
        if (!encoder_) throw std::runtime_error("Cannot allocate basemap frame encoder");
        compressed_.resize(ZSTD_compressBound(maxFrameVertices * sizeof(Position)));
        db_.exec("PRAGMA journal_mode=OFF; PRAGMA synchronous=OFF; PRAGMA temp_store=MEMORY;"
                 " PRAGMA locking_mode=EXCLUSIVE; PRAGMA cache_size=-4096;");
        db_.exec(("PRAGMA user_version=" + std::to_string(grid_.formatVersion)).c_str());
        db_.exec(("PRAGMA application_id=" + std::to_string(applicationId)).c_str());
        // Append payloads by increasing ordinal so an out-of-order page
        // never forces SQLite to rebalance a tree of large blobs. The
        // compact page index includes the rowid (ordinal) for ordered reads.
        db_.exec("BEGIN;"
                 " CREATE TABLE metadata(resolution,version,fingerprint,generation,pages,frames,vertices,peak_work,"
                 " elapsed,source_time,clip_time,triangle_time,zstd_time,write_time,crs,attribution,license,"
                 " archive_bytes, source_bytes);"
                 " CREATE TABLE geometry_options(wrap_antimeridian INTEGER NOT NULL);"
                 " CREATE TABLE pages(id INTEGER PRIMARY KEY,vertices INTEGER,frames INTEGER,max_compressed INTEGER);"
                 " CREATE TABLE subdivisions(id INTEGER PRIMARY KEY);"
                 " CREATE TABLE frames(id INTEGER, ordinal INTEGER PRIMARY KEY, vertices INTEGER,"
                 " checksum INTEGER, payload BLOB);"
                 " CREATE INDEX frames_by_page ON frames(id);");
        frame_ = std::make_unique<Query>(db_, "INSERT INTO frames VALUES(?1,?2,?3,?4,?5)");
        page_ = std::make_unique<Query>(db_, "INSERT INTO pages VALUES(?1,?2,1,?3)"
            " ON CONFLICT(id) DO UPDATE SET vertices=vertices+excluded.vertices, frames=frames+1,"
            " max_compressed=max(max_compressed,excluded.max_compressed)");
        existing_ = std::make_unique<Query>(db_, "SELECT vertices FROM pages WHERE id=?1");
    }

    void append(const GeometryBatch& batch, BasemapPreparationStats& stats) {
        stats.clipping += batch.clipping;
        stats.triangulation += batch.triangulation;
        if (grid_.resolution == BasemapResolution::full && !bufferMemory_) {
            bufferMemory_ = resources_.tryReserve(ResourceKind::preparation,
                bufferedPageCount * (bufferedVertices * sizeof(Position) + sizeof(BufferedPage) + 128));
            if (bufferMemory_) {
                stats.peakWorkingBytes = std::max(stats.peakWorkingBytes, resources_.snapshot().temporaryBytes);
            }
        }
        for (const auto& [id, geometry] : batch.pages) {
            if (geometry.vertices.empty()) continue;
            if (bufferMemory_) buffer(id, geometry.vertices, stats);
            else writePage(basePage(id), geometry.vertices, stats);
        }
    }

    void flush(BasemapPreparationStats& stats) {
        while (!buffered_.empty()) {
            const auto& entry = buffered_.back();
            writePage(basePage(entry.id), entry.positions, stats);
            buffered_.pop_back();
        }
        bufferMemory_.reset();
    }

    void finish(const BasemapSource& source, BasemapPreparationStats& stats) {
        checkStop(stop_);
        Query policy(db_, "INSERT INTO geometry_options VALUES(?1)");
        policy.bind(1, static_cast<sqlite3_int64>(source.wrapAntimeridian));
        policy.execute();
        Query count(db_, "SELECT count(*) FROM pages");
        if (!count.next()) throw std::runtime_error("Cannot read basemap mesh page count");
        stats.pages = static_cast<std::size_t>(count.number(0));
        Query meta(db_, "INSERT INTO metadata VALUES(?1,?2,?3,?4,?5,?6,?7,?8,?9,?10,"
                        "?11,?12,?13,?14,'EPSG:4326',?15,?16,?17,?18)");
        const std::string generation = source.fingerprint + "-" + std::to_string(chart::platform::getpid()) + "-" +
            std::to_string(Clock::now().time_since_epoch().count());
        // Portable metadata IDs stay 1 through 4 for existing low through full meshes.
        meta.bind(1, 1 + static_cast<sqlite3_int64>(source.resolution));
        meta.bind(2, source.version);
        meta.bind(3, source.fingerprint);
        meta.bind(4, generation);
        meta.bind(5, static_cast<sqlite3_int64>(stats.pages));
        meta.bind(6, static_cast<sqlite3_int64>(stats.frames));
        meta.bind(7, static_cast<sqlite3_int64>(stats.vertices));
        meta.bind(8, static_cast<sqlite3_int64>(stats.peakWorkingBytes));
        meta.bind(9, stats.elapsed.count());
        meta.bind(10, stats.sourceRead.count());
        meta.bind(11, stats.clipping.count());
        meta.bind(12, stats.triangulation.count());
        meta.bind(13, stats.compression.count());
        meta.bind(14, stats.diskWrite.count());
        meta.bind(15, source.attribution);
        meta.bind(16, source.license);
        meta.bind(17, static_cast<sqlite3_int64>(source.archiveBytes));
        meta.bind(18, static_cast<sqlite3_int64>(source.sourceBytes));
        meta.execute();
        timeWork(stats.diskWrite, [&] { db_.exec("COMMIT;"); });
    }

private:
    // Consecutive source records frequently contribute to the same mesh
    // partition. Keep a bounded set of recent fragments until a frame can
    // be compressed and inserted in one operation.
    struct BufferedPage {
        int id;
        std::vector<Position> positions;
    };
    static constexpr std::size_t bufferedPageCount = 16;
    static constexpr std::size_t bufferedVertices = 8190;

    [[nodiscard]] BasemapPage basePage(int id) const {
        return grid_.page(id % grid_.width, id / grid_.width);
    }

    void buffer(int id, std::span<const Position> positions, BasemapPreparationStats& stats) {
        auto entry = std::ranges::find(buffered_, id, &BufferedPage::id);
        if (positions.size() >= bufferedVertices) {
            if (entry != buffered_.end()) {
                writePage(basePage(id), entry->positions, stats);
                buffered_.erase(entry);
            }
            writePage(basePage(id), positions, stats);
            return;
        }
        if (entry == buffered_.end()) {
            if (buffered_.size() == bufferedPageCount) {
                entry = std::prev(buffered_.end());
                writePage(basePage(entry->id), entry->positions, stats);
                entry->id = id;
                entry->positions.clear();
            } else {
                buffered_.push_front({id, {}});
                entry = buffered_.begin();
                entry->positions.reserve(bufferedVertices);
            }
        } else if (positions.size() > bufferedVertices - entry->positions.size()) {
            writePage(basePage(id), entry->positions, stats);
            entry->positions.clear();
        }
        entry->positions.insert(entry->positions.end(), positions.begin(), positions.end());
        buffered_.splice(buffered_.begin(), buffered_, entry);
    }

    void writeFrames(sqlite3_int64 id, std::span<const Position> remaining, BasemapPreparationStats& stats) {
        while (!remaining.empty()) {
            checkStop(stop_);
            const auto positions = remaining.first(std::min(maxFrameVertices, remaining.size()));
            const auto* bytes = reinterpret_cast<const std::uint8_t*>(positions.data());
            std::span<const std::uint8_t> compressed;
            timeWork(stats.compression, [&] {
                const auto size = ZSTD_compressCCtx(encoder_.get(), compressed_.data(), compressed_.size(),
                                                    bytes, positions.size_bytes(), 1);
                if (ZSTD_isError(size)) throw std::runtime_error(ZSTD_getErrorName(size));
                compressed = std::span(compressed_).first(size);
            });
            // IDs remain unique across migrations even when final frame count shrinks.
            const auto ordinal = serial_++;
            const auto count = static_cast<sqlite3_int64>(positions.size());
            checkDiskSpace(compressed.size() + compressed.size() / 3 + 128);
            timeWork(stats.diskWrite, [&] {
                page_->bind(1, id);
                page_->bind(2, count);
                page_->bind(3, static_cast<sqlite3_int64>(compressed.size()));
                page_->execute();
                frame_->bind(1, id);
                frame_->bind(2, ordinal);
                frame_->bind(3, count);
                frame_->bind(4, frameChecksum(id, ordinal, count, compressed));
                frame_->bind(5, compressed);
                frame_->execute();
            });
            ++stats.frames;
            stats.vertices += positions.size();
            remaining = remaining.subspan(positions.size());
        }
    }

    // Repartition existing triangles in projected integer coordinates. Every
    // neighbouring child gets the same rounded intersection at a shared edge.
    void writeChildren(const BasemapPage& parent, std::span<const Position> positions,
                       BasemapPreparationStats& stats) {
        constexpr std::size_t fragmentVertices = 4092;
        // Clipping a triangle by four half planes leaves at most seven
        // corners, emitted as at most five triangles.
        constexpr std::size_t maxClippedTriangleVertices = 15;
        std::vector<Position> clipped;
        clipped.reserve(std::min(fragmentVertices + maxClippedTriangleVertices,
                                 positions.size() * (maxClippedTriangleVertices / 3)));
        const auto origin = grid_.origin(parent.bounds);
        for (unsigned quadrant = 0; quadrant < 4; ++quadrant) {
            checkStop(stop_);
            const auto child = grid_.child(parent, quadrant);
            const auto bottom = grid_.position({child.bounds.west, child.bounds.south}, origin);
            const auto top = grid_.position({child.bounds.east, child.bounds.north}, origin);
            const auto center = grid_.position(grid_.origin(child.bounds), origin);
            for (std::size_t i = 0; i < positions.size();) {
                timeWork(stats.clipping, [&] {
                    for (; i < positions.size() && clipped.size() < fragmentVertices; i += 3) {
                        if (i % (256 * 3) == 0) checkStop(stop_);
                        clipTriangle(positions.subspan(i, 3), bottom, top, center, clipped);
                    }
                });
                if (!clipped.empty()) writePage(child, clipped, stats);
                clipped.clear();
            }
        }
    }

    static void clipTriangle(std::span<const Position> triangle, Position bottom, Position top,
                             Position center, std::vector<Position>& out) {
        std::array<Position, 8> polygon{}, scratch{};
        std::ranges::copy(triangle, polygon.begin());
        std::size_t count = 3;
        const auto clip = [&](std::int32_t Position::*axis, std::int32_t Position::*across,
                              std::int32_t edge, bool maximum) {
            std::size_t next = 0;
            const auto inside = [&](Position p) { return maximum ? p.*axis <= edge : p.*axis >= edge; };
            const auto append = [&](Position p) {
                if (!next || scratch[next - 1] != p) scratch[next++] = p;
            };
            auto previous = polygon[count - 1];
            for (std::size_t i = 0; i < count; ++i) {
                const auto current = polygon[i];
                if (inside(previous) != inside(current)) {
                    // Always interpolate from the smaller axis value so
                    // oppositely directed copies round to the same location.
                    auto a = previous, b = current;
                    if (a.*axis > b.*axis) std::swap(a, b);
                    const auto ratio = static_cast<double>(edge - a.*axis) / (b.*axis - a.*axis);
                    Position crossing;
                    crossing.*axis = edge;
                    crossing.*across = static_cast<std::int32_t>(std::llround(
                        a.*across + ratio * (b.*across - a.*across)));
                    append(crossing);
                }
                if (inside(current)) append(current);
                previous = current;
            }
            if (next > 1 && scratch[0] == scratch[next - 1]) --next;
            std::swap(polygon, scratch);
            count = next;
            return count >= 3;
        };
        if (!clip(&Position::x, &Position::y, bottom.x, false) ||
            !clip(&Position::x, &Position::y, top.x, true) ||
            !clip(&Position::y, &Position::x, bottom.y, false) ||
            !clip(&Position::y, &Position::x, top.y, true)) return;

        const auto local = [&](Position p) { return Position{p.x - center.x, p.y - center.y}; };
        for (std::size_t i = 1; i + 1 < count; ++i) {
            const auto a = polygon.front(), b = polygon[i], c = polygon[i + 1];
            if (static_cast<std::int64_t>(b.x - a.x) * (c.y - a.y) ==
                static_cast<std::int64_t>(b.y - a.y) * (c.x - a.x)) continue;
            out.insert(out.end(), {local(a), local(b), local(c)});
        }
    }

    void writePage(const BasemapPage& page, std::span<const Position> positions, BasemapPreparationStats& stats) {
        const auto id = grid_.id(page);
        if (splits_.contains(id)) {
            writeChildren(page, positions, stats);
            return;
        }
        existing_->bind(1, id);
        const auto vertices = existing_->next() ? static_cast<std::size_t>(existing_->number(0)) : 0;
        existing_->reset();
        if (positions.size() <= maxPageVertices - vertices) {
            writeFrames(id, positions, stats);
            return;
        }
        if (page.subdivision >= subdivisionLimit / 4) {
            throw GridDensity("Basemap mesh remains too dense after spatial subdivision");
        }
        splits_.insert(id);
        Query addSplit(db_, "INSERT INTO subdivisions VALUES(?1)");
        addSplit.bind(1, id);
        addSplit.execute();

        {
            std::vector<Position> old;
            old.reserve(vertices);
            {
                Query frames(db_, "SELECT vertices,payload FROM frames WHERE id=?1 ORDER BY ordinal");
                frames.bind(1, id);
                while (frames.next()) {
                    checkStop(stop_);
                    const auto size = static_cast<std::size_t>(frames.number(0));
                    const auto decoded = zstdDecompress(frames.bytes(1), size * sizeof(Position));
                    const auto offset = old.size();
                    old.resize(offset + size);
                    std::memcpy(old.data() + offset, decoded.data(), decoded.size());
                    --stats.frames;
                    stats.vertices -= size;
                }
            }
            Query removeFrames(db_, "DELETE FROM frames WHERE id=?1");
            removeFrames.bind(1, id);
            removeFrames.execute();
            Query removePage(db_, "DELETE FROM pages WHERE id=?1");
            removePage.bind(1, id);
            removePage.execute();
            if (!old.empty()) writeChildren(page, old, stats);
        }
        writeChildren(page, positions, stats);
    }

    void checkDiskSpace(std::size_t writing) {
        if (writing && writing <= diskAllowance_) {
            diskAllowance_ -= writing;
            return;
        }
        const auto minimumFree = currentJobPriority() == Priority::nearbyChart ? backgroundBasemapFreeBytes : 16U << 20;
        constexpr auto recheckAfter = 8U << 20;
        const auto available = fs::space(parent_).available;
        if (available < minimumFree + writing) throw ResourcePressure("Insufficient basemap preparation disk space");
        diskAllowance_ = std::min<std::uintmax_t>(available - minimumFree - writing, recheckAfter);
    }

    Database db_;
    const std::stop_token stop_;
    fs::path parent_;
    Grid grid_;
    const ResourceManager& resources_;
    std::optional<ResourceReservation> bufferMemory_;
    std::list<BufferedPage> buffered_;
    std::unique_ptr<ZSTD_CCtx, decltype(&ZSTD_freeCCtx)> encoder_{ZSTD_createCCtx(), ZSTD_freeCCtx};
    std::vector<std::uint8_t> compressed_;
    std::int64_t serial_{};
    std::size_t diskAllowance_{};
    std::unordered_set<sqlite3_int64> splits_;
    std::unique_ptr<Query> frame_, page_, existing_;
};

void validateLayer(OGRLayer& layer) {
    const auto type = wkbFlatten(layer.GetGeomType());
    if (type != wkbPolygon && type != wkbMultiPolygon) {
        throw std::runtime_error("Basemap shapefile must contain polygons");
    }
    const auto* source = layer.GetSpatialRef();
    OGRSpatialReference wgs84;
    if (wgs84.importFromEPSG(4326) != OGRERR_NONE) throw std::runtime_error("Cannot initialize EPSG:4326");
    wgs84.SetAxisMappingStrategy(OAMS_TRADITIONAL_GIS_ORDER);
    const char* options[] = {"IGNORE_DATA_AXIS_TO_SRS_AXIS_MAPPING=YES", nullptr};
    if (!source || !source->IsSame(&wgs84, options)) {
        throw std::runtime_error("Basemap shapefile must use WGS 84 longitude and latitude");
    }
}

class GeometryPipeline {
public:
    GeometryPipeline(Grid grid, WorkerPool& pool, const ResourceManager& resources, MeshWriter& output,
                     BasemapPreparationStats& statistics, std::stop_token stop)
        : grid_(grid), pool_(pool), resources_(resources), output_(output), stats_(statistics), stop_(stop),
          concurrency_(std::max<std::size_t>(1, std::min(static_cast<std::size_t>(pool.size()) * 2,
              resources.snapshot().budget.temporaryBytes / (4U << 20)))) {}

    ~GeometryPipeline() {
        // Futures from the shared WorkerPool do not join automatically. Its
        // workers may still own geometry and reservations during unwinding.
        cancel_.request_stop();
        for (auto& result : pending_) result.wait();
    }

    void append(const OGRGeometry& shape, bool geographicWrap) {
        const auto bytes = shape.WkbSize();
        if (!bytes || bytes > maximumBasemapShapeRecordBytes) throw ResourcePressure("Basemap source geometry size limit");
        if (rawBytes_ && bytes > sourceBatchBytes - std::min(sourceBatchBytes, rawBytes_)) submit();
        // The caller reserves the source geometry and the producer batch
        // separately from the jobs. Hand off an allocation before queueing.
        GeometryPart part{GeometryBytes(bytes), geographicWrap};
        if (shape.exportToWkb(wkbNDR, part.bytes.data()) != OGRERR_NONE) {
            throw std::runtime_error("Cannot stage basemap polygon geometry");
        }
        source_.push_back(std::move(part));
        rawBytes_ += bytes;
        if (rawBytes_ >= sourceBatchBytes) submit();
    }

    void finish() {
        submit();
        while (!pending_.empty()) consume();
    }

private:
    void submit() {
        if (source_.empty()) return;
        checkStop(stop_);
        while (pending_.size() >= concurrency_) consume();
        // OGR export, GEOS clipping or CDT workspaces, and the packed
        // vertices overlap. Earcut releases its temporary nodes before the
        // edge check and projection allocate their scratch. Its indices and
        // per-vertex workspace fit within the GEOS allowance, and the
        // constant covers many small source records and clipped boundaries.
        const auto estimate = rawBytes_ * 14 + (3U << 20);
        auto reservation = resources_.tryReserve(ResourceKind::preparation, estimate);
        while (!reservation && !pending_.empty()) {
            consume();
            reservation = resources_.tryReserve(ResourceKind::preparation, estimate);
        }
        if (!reservation) {
            output_.flush(stats_);
            reservation = resources_.tryReserve(ResourceKind::preparation, estimate);
        }
        // A chart may temporarily need the working memory in the middle of
        // Full. Wait for a release before throwing away the staged database.
        if (!reservation && currentJobPriority() == Priority::nearbyChart) {
            const auto deadline = Clock::now() + std::chrono::seconds(30);
            while (!stop_.stop_requested() && Clock::now() < deadline) {
                const auto sequence = resources_.snapshot().releaseSequence;
                reservation = resources_.tryReserve(ResourceKind::preparation, estimate);
                if (reservation || !resources_.waitForRelease(sequence, stop_, deadline - Clock::now())) break;
            }
        }
        if (!reservation) throw ResourcePressure("Basemap geometry preparation working memory");
        stats_.peakWorkingBytes = std::max(stats_.peakWorkingBytes, resources_.snapshot().temporaryBytes);
        auto batch = std::exchange(source_, {});
        rawBytes_ = 0;
        auto build = [grid = grid_, stop = cancel_.get_token(), stopExternal = stop_, source = std::move(batch),
                      charge = std::move(*reservation)]() mutable {
            std::stop_source combined;
            const auto cancel = [&combined] { combined.request_stop(); };
            std::stop_callback first(stop, cancel);
            std::stop_callback second(stopExternal, cancel);
            auto result = MeshBuilder(grid, combined.get_token(), std::move(charge)).build(source);
            std::vector<GeometryPart>().swap(source);
            result.releaseWorkspace();
            return result;
        };
        if (currentJobPriority() != Priority::nearbyChart) {
            pending_.push_back(pool_.submit(Priority::visibleChart, std::move(build)));
            return;
        }
        // The viewer admits a single batch at the lowest priority. Do not
        // wait for unrelated chart work on shutdown if it is still queued.
        auto task = std::make_shared<std::packaged_task<GeometryBatch()>>(std::move(build));
        auto result = task->get_future();
        std::optional<Scheduler::JobId> id;
        while (!(id = pool_.tryPostTracked(Priority::nearbyChart, [task] { (*task)(); }))) {
            checkStop(stop_);
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
        task.reset();
        const std::stop_callback cancel(stop_, [&] { pool_.cancelQueued(*id); });
        output_.append(result.get(), stats_);
    }

    void consume() {
        auto result = std::move(pending_.front());
        pending_.pop_front();
        output_.append(result.get(), stats_);
    }

    const Grid grid_;
    WorkerPool& pool_;
    const ResourceManager& resources_;
    MeshWriter& output_;
    BasemapPreparationStats& stats_;
    std::stop_token stop_;
    const std::size_t concurrency_;
    std::stop_source cancel_;
    std::vector<GeometryPart> source_;
    std::deque<std::future<GeometryBatch>> pending_;
    std::size_t rawBytes_{};
};

void generate(const fs::path& staged, const BasemapSource& source, Grid grid, std::size_t largestRecord,
              WorkerPool* sharedPool, unsigned jobs,
              const ResourceManager& resources, BasemapPreparationStats& stats, std::stop_token stop,
              Clock::time_point started, const BasemapPreparationObserver& observer,
              BasemapPreparationProgress& progress) {
    auto index = source.shapefile;
    index.replace_extension(".shx");
    const auto indexBytes = fs::file_size(index);
    // Writer scratch includes one migrated leaf and one clipping fragment
    // per active subdivision level. Descendants compress at most a fragment.
    // Full-size compression frames are only written at the root.
    const auto workingBytes = sqliteWriteCache + (4U << 20) + largestRecord * 3;
    if (indexBytes > std::numeric_limits<std::size_t>::max() - workingBytes) {
        throw ResourcePressure("Basemap shapefile index is too large");
    }
    auto producer = resources.tryReserve(ResourceKind::preparation, workingBytes + static_cast<std::size_t>(indexBytes));
    if (!producer) throw ResourcePressure("Basemap shapefile and SQLite working memory");
    registerGdalDrivers();
    using Dataset = std::unique_ptr<GDALDataset, decltype(&GDALClose)>;
    const char* drivers[] = {"ESRI Shapefile", nullptr};
    Dataset dataset(static_cast<GDALDataset*>(GDALOpenEx(chart::platform::narrow(source.shapefile).c_str(),
        GDAL_OF_READONLY | GDAL_OF_VECTOR, drivers, nullptr, nullptr)), GDALClose);
    auto* layer = dataset && dataset->GetLayerCount() == 1 ? dataset->GetLayer(0) : nullptr;
    if (!layer) throw std::runtime_error("Cannot open basemap shapefile: " + source.shapefile.string());
    validateLayer(*layer);
    std::vector<const char*> ignored{"OGR_STYLE"};
    const auto* fields = layer->GetLayerDefn();
    for (int i = 0; i < fields->GetFieldCount(); ++i) ignored.push_back(fields->GetFieldDefn(i)->GetNameRef());
    ignored.push_back(nullptr);
    if (layer->SetIgnoredFields(ignored.data()) != OGRERR_NONE) {
        throw std::runtime_error("Cannot configure basemap shapefile fields");
    }
    MeshWriter writer(staged, grid, resources, stop);
    const auto ownedPool = sharedPool ? nullptr : std::make_unique<WorkerPool>(jobs, nullptr,
        WorkerPool::CountPolicy::headless);
    GeometryPipeline pipeline(grid, sharedPool ? *sharedPool : *ownedPool, resources, writer, stats, stop);
    layer->ResetReading();
    auto nextProgress = Clock::now() + std::chrono::seconds(2);
    if (observer) {
        progress.totalFeatures = static_cast<std::uint64_t>(std::max<GIntBig>(0, layer->GetFeatureCount(false)));
        observer(progress);
    }
    using Feature = std::unique_ptr<OGRFeature, decltype(&OGRFeature::DestroyFeature)>;
    for (;;) {
        checkStop(stop);
        Feature feature(nullptr, OGRFeature::DestroyFeature);
        timeWork(stats.sourceRead, [&] {
            CPLErrorReset();
            feature.reset(layer->GetNextFeature());
        });
        if (!feature) {
            if (CPLGetLastErrorType() >= CE_Failure) throw std::runtime_error("Cannot read basemap shapefile geometry");
            break;
        }
        if (const auto* shape = feature->GetGeometryRef(); shape && !shape->IsEmpty()) {
            const auto type = wkbFlatten(shape->getGeometryType());
            if (type != wkbPolygon && type != wkbMultiPolygon) {
                throw std::runtime_error("Unexpected geometry in basemap shapefile");
            }
            pipeline.append(*shape, source.wrapAntimeridian);
        }
        ++progress.featuresRead;
        if (observer && Clock::now() >= nextProgress) {
            observer(progress);
            nextProgress = Clock::now() + std::chrono::seconds(2);
        }
    }
    progress.stage = BasemapPreparationProgress::Stage::finishing;
    if (observer) observer(progress);
    pipeline.finish();
    writer.flush(stats);
    stats.elapsed = Clock::now() - started;
    writer.finish(source, stats);
}

struct MeshFileStamp {
    chart::platform::Device device;
    chart::platform::Inode inode;
    chart::platform::Offset bytes;
    decltype(timespec::tv_sec) seconds;
    decltype(timespec::tv_nsec) nanoseconds;

    bool operator==(const MeshFileStamp&) const = default;
};

std::optional<MeshFileStamp> meshFileStamp(const fs::path& path) {
    chart::platform::FileInfo info{};
    if (chart::platform::stat(path, &info) != 0 || !S_ISREG(info.st_mode) || info.st_size < 0) return {};
    return MeshFileStamp{info.st_dev, info.st_ino, info.st_size, info.st_mtim.tv_sec, info.st_mtim.tv_nsec};
}

class LevelReader {
public:
    LevelReader(const fs::path& path, MeshFileStamp file, BasemapResolution resolution,
                const ResourceManager* resources)
        : directory(path.parent_path()), stamp(file) {
        if (resources) {
            auto reservation = resources->tryReserve(ResourceKind::basemapIndex, sqliteReadCache + (128U << 10));
            if (!reservation) throw ResourcePressure("Basemap spatial index budget");
            charge = std::move(*reservation);
        }
        // Preparation only publishes complete files via atomic rename. SQLite
        // can keep the opened inode without journal probes for each page read.
        db = std::make_unique<Database>(path, SQLITE_OPEN_READONLY | SQLITE_OPEN_PRIVATECACHE | SQLITE_OPEN_NOMUTEX |
                                       SQLITE_OPEN_URI);
        sqlite3_limit(db->get(), SQLITE_LIMIT_LENGTH, 1024 * 1024);
        db->exec("PRAGMA query_only=ON; PRAGMA trusted_schema=OFF; PRAGMA cache_size=-512;");
        metadata = readMetadata(*db, resolution, static_cast<std::uintmax_t>(stamp.bytes));
        Query count(*db, "SELECT count(*) FROM subdivisions");
        if (!count.next() || count.number(0) < 0 || count.number(0) > 1'000'000) {
            throw std::runtime_error("Invalid basemap subdivision index size");
        }
        const auto size = static_cast<std::size_t>(count.number(0));
        if (resources && !charge.tryGrow(size * 64)) throw ResourcePressure("Basemap subdivision index budget");
        splits.reserve(size);
        const Grid grid(resolution, metadata.formatVersion);
        Query rows(*db, "SELECT id FROM subdivisions");
        while (rows.next()) {
            const auto id = rows.number(0);
            const auto cell = id / subdivisionLimit;
            const auto branch = id % subdivisionLimit;
            if (cell < 0 || cell >= grid.width * grid.height || branch <= 0 || branch >= subdivisionLimit / 4 ||
                (std::bit_width(static_cast<std::uint32_t>(branch)) - 1) % 2) {
                throw std::runtime_error("Invalid basemap subdivision index entry");
            }
            splits.insert(id);
        }
        if (meshFileStamp(path) != stamp) throw std::runtime_error("Basemap mesh changed while it was opened");
    }

    [[nodiscard]] fs::path damageMarker() const {
        Xxh64 checksum;
        checksum.add(metadata.generation.data(), metadata.generation.size());
        return directory / ("damaged-" + std::to_string(checksum.value()));
    }

    [[noreturn]] void corrupt(const char* message) const {
        if (packed) throw std::runtime_error(message);
        const auto marker = damageMarker();
        const auto descriptor = chart::platform::open(marker, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
        if (descriptor >= 0) chart::platform::close(descriptor);
        throw std::runtime_error(message);
    }

    std::timed_mutex mutex;
    fs::path directory;
    MeshFileStamp stamp;
    bool packed{};
    ResourceReservation charge;
    std::unique_ptr<Database> db;
    FileMetadata metadata;
    std::unordered_set<sqlite3_int64> splits;
};

Tile waterTile(Bounds bounds, Point origin) {
    Tile water{};
    water.origin = origin;
    water.bounds = bounds;
    water.layer = ChartLayer::basemapWater;
    const auto waterColor = paletteToken(basemapWaterPaletteIndex);
    const Point sw{bounds.west, bounds.south}, se{bounds.east, bounds.south},
                nw{bounds.west, bounds.north}, ne{bounds.east, bounds.north};
    auto& positions = water.vertices.uniform(waterColor);
    positions.reserve(6);
    for (const auto point : {sw, se, ne, sw, ne, nw}) {
        positions.push_back({static_cast<float>(point.x - origin.x), static_cast<float>(point.y - origin.y)});
    }
    return water;
}

} // namespace

std::filesystem::path preparedBasemapPath(const std::filesystem::path& cacheDir, BasemapResolution resolution) {
    return cacheDir / "basemap" / "prepared" / names[levelIndex(resolution)] / "mesh.sqlite";
}

std::filesystem::path mountedBasemapPath(const std::filesystem::path& cacheDir, BasemapResolution resolution) {
    auto file = preparedBasemapPath(cacheDir, resolution);
    if (meshFileStamp(file)) return file;
    for (const auto& root : packRoots())
        if (root.parent_path().filename() == "world-shapes") return preparedBasemapPath(root, resolution);
    return file;
}

std::filesystem::path basemapPreparationLockPath(const std::filesystem::path& cacheDir, BasemapResolution resolution) {
    return preparedBasemapPath(cacheDir, resolution).parent_path() / "prepare.lock";
}

std::uintmax_t preparedBasemapTemporaryBytes(const std::filesystem::path& cacheDir) {
    std::uintmax_t bytes{};
    for (const auto level : levels) {
        std::error_code error;
        auto item = fs::directory_iterator(preparedBasemapPath(cacheDir, level).parent_path(), error);
        for (; !error && item != fs::directory_iterator(); item.increment(error)) {
            if (!item->path().filename().string().starts_with(stagedFilePrefix)) continue;
            std::error_code sizeError;
            const auto size = item->file_size(sizeError);
            if (!sizeError && size <= std::numeric_limits<std::uintmax_t>::max() - bytes) bytes += size;
        }
    }
    return bytes;
}

namespace {

void validateInstalledSource(const fs::path& cacheDir, const BasemapSource& source, std::stop_token stop) {
    const auto root = cacheDir / "basemap";
    if (!fs::exists(root / "manifest.json")) return;
    const auto installed = installedBasemapSources(cacheDir, stop);
    const auto current = std::ranges::find(installed, source.resolution, &BasemapSource::resolution);
    if (current == installed.end() || current->fingerprint != source.fingerprint || current->version != source.version ||
        current->wrapAntimeridian != source.wrapAntimeridian) {
        throw std::runtime_error("Basemap source changed during preparation. Prepare the current version again");
    }
}

BasemapPreparationStats prepareBasemapWithPool(const std::filesystem::path& cacheDir, const BasemapSource& source,
    WorkerPool* sharedPool, std::size_t jobs, const ResourceManager& resources, std::stop_token stop,
    const BasemapPreparationObserver& observer) {
    const auto started = Clock::now();
    const auto path = preparedBasemapPath(cacheDir, source.resolution);
    const auto directory = path.parent_path();
    fs::create_directories(directory);
    const CacheLock lock(basemapPreparationLockPath(cacheDir, source.resolution), stop);
    if (source.version.empty() || source.fingerprint.empty() || source.attribution.empty() || source.license.empty()) {
        throw std::invalid_argument("Basemap source metadata is incomplete");
    }
    if (jobs > std::numeric_limits<unsigned>::max()) throw std::invalid_argument("Basemap worker count is too large");
    for (const auto& item : fs::directory_iterator(directory)) {
        if (item.path().filename().string().starts_with(stagedFilePrefix) && item.is_regular_file()) {
            fs::remove(item.path());
        }
    }
    const auto sourceLockPath = cacheDir / "basemap" / "operation.lock";
    {
        const CacheLock sourceLock(sourceLockPath, stop);
        validateInstalledSource(cacheDir, source, stop);
        if (const auto file = meshFileStamp(path)) {
            try {
                const LevelReader reader(path, *file, source.resolution, nullptr);
                if (reader.metadata.fingerprint == source.fingerprint && reader.metadata.version == source.version &&
                    reader.metadata.wrapAntimeridian == source.wrapAntimeridian &&
                    !fs::exists(reader.damageMarker())) {
                    auto stats = reader.metadata.statistics;
                    stats.elapsed = Clock::now() - started;
                    return stats;
                }
            } catch (const std::exception&) {
                // Keep the previous name until a complete replacement is durable.
            }
        }
    }
    const auto largestRecord = largestBasemapShapefileRecord(source.shapefile, stop);
    const auto format = source.resolution == BasemapResolution::full && largestRecord <= halfDegreeMaximumRecordBytes
        ? halfDegreeFullFormat : legacyMeshFormat;
    std::optional<StagedFile> staged;
    BasemapPreparationStats statistics;
    BasemapPreparationProgress progress{BasemapPreparationProgress::Stage::reading};
    const auto prepareGrid = [&](int meshFormat) {
        staged.emplace(path);
        generate(staged->path(), source, Grid(source.resolution, meshFormat), largestRecord, sharedPool,
                 static_cast<unsigned>(jobs), resources, statistics, stop, started, observer, progress);
    };
    try {
        prepareGrid(format);
    } catch (const GridDensity&) {
        if (format != halfDegreeFullFormat) throw;
        checkStop(stop);
        staged.reset();
        statistics = {};
        progress = {BasemapPreparationProgress::Stage::reading};
        prepareGrid(legacyMeshFormat);
    }
    checkStop(stop);
    progress.stage = BasemapPreparationProgress::Stage::publishing;
    if (observer) observer(progress);
    checkStop(stop);
    synchronize(staged->path(), 0);
    statistics.preparedBytes = fs::file_size(staged->path());
    {
        // Install/import releases its source lock while expensive preparation
        // runs. Recheck the source identity before publishing the result.
        const CacheLock sourceLock(sourceLockPath, stop);
        validateInstalledSource(cacheDir, source, stop);
        checkStop(stop);
        staged->publish();
        synchronize(directory, O_DIRECTORY);
    }
    statistics.elapsed = Clock::now() - started;
    return statistics;
}

} // namespace

BasemapPreparationStats prepareBasemap(const std::filesystem::path& cacheDir, const BasemapSource& source,
    std::size_t jobs, const ResourceManager& resources, std::stop_token stop,
    const BasemapPreparationObserver& observer) {
    return prepareBasemapWithPool(cacheDir, source, nullptr, jobs, resources, stop, observer);
}

BasemapPreparationStats prepareBasemap(const std::filesystem::path& cacheDir, const BasemapSource& source,
    WorkerPool& pool, const ResourceManager& resources, std::stop_token stop,
    const BasemapPreparationObserver& observer) {
    return prepareBasemapWithPool(cacheDir, source, &pool, 0, resources, stop, observer);
}

struct BasemapMeshStore::Impl {
    std::array<std::shared_ptr<LevelReader>, levels.size()> sources;
    bool resourceLimited{};
};

BasemapMeshStore::BasemapMeshStore(const std::filesystem::path& cacheDir, const ResourceManager* resources,
                                   const BasemapMeshStore* prior)
    : impl_(std::make_unique<Impl>()) {
    for (const auto level : levels) {
        const auto index = levelIndex(level);
        const auto file = mountedBasemapPath(cacheDir, level);
        const bool packed = file != preparedBasemapPath(cacheDir, level);
        const auto stamp = meshFileStamp(file);
        if (!stamp) continue;
        auto previous = prior ? prior->impl_->sources[index] : nullptr;
        try {
            if (previous && (previous->directory != file.parent_path() || fs::exists(previous->damageMarker()))) {
                previous.reset();
            }
            if (previous && previous->stamp == *stamp) {
                impl_->sources[index] = std::move(previous);
                continue;
            }
            auto source = std::make_shared<LevelReader>(file, *stamp, level, resources);
            source->packed = packed;
            if (!fs::exists(source->damageMarker())) impl_->sources[index] = std::move(source);
        } catch (const ResourcePressure&) {
            impl_->resourceLimited = true;
            impl_->sources[index] = std::move(previous);
        } catch (const std::exception&) {
            // An absent, interrupted or unsupported generation leaves the
            // closest prepared coarser level (or Natural Earth) available.
        }
    }
}

BasemapMeshStore::~BasemapMeshStore() = default;

bool BasemapMeshStore::available(BasemapResolution resolution) const {
    return static_cast<bool>(impl_->sources[levelIndex(resolution)]);
}

bool BasemapMeshStore::resourceLimited() const { return impl_->resourceLimited; }

const std::string& BasemapMeshStore::version(BasemapResolution resolution) const {
    const auto& source = impl_->sources[levelIndex(resolution)];
    static const std::string missing;
    return source ? source->metadata.version : missing;
}

const std::string& BasemapMeshStore::identity(BasemapResolution resolution) const {
    const auto& source = impl_->sources[levelIndex(resolution)];
    static const std::string missing;
    return source ? source->metadata.generation : missing;
}

const std::string& BasemapMeshStore::sourceFingerprint(BasemapResolution resolution) const {
    const auto& source = impl_->sources[levelIndex(resolution)];
    static const std::string missing;
    return source ? source->metadata.fingerprint : missing;
}

BasemapPreparationStats BasemapMeshStore::statistics(BasemapResolution resolution) const {
    const auto& source = impl_->sources[levelIndex(resolution)];
    return source ? source->metadata.statistics : BasemapPreparationStats{};
}

std::vector<BasemapPage> BasemapMeshStore::pages(BasemapResolution resolution, Bounds projectedBounds,
    std::size_t limit, std::stop_token stop) const {
    const auto& source = impl_->sources[levelIndex(resolution)];
    if (!source || !limit || !projectedBounds.valid()) return {};
    const Grid grid(resolution, source->metadata.formatVersion);
    constexpr auto half = worldWidth * 0.5;
    const auto span = std::min(worldWidth, projectedBounds.east - projectedBounds.west);
    auto west = std::fmod(projectedBounds.west + half, worldWidth);
    if (west < 0) west += worldWidth;
    const auto divide = [&](double position) {
        return static_cast<int>(std::floor(position / (grid.degrees * metersPerDegree)));
    };
    // Expand the candidate range by one quantization step, then test each
    // stored boundary exactly. A rounded seam can be on either side of its
    // unrounded grid index. The first column can also intersect on two copies.
    const auto first = divide(west - grid.quantum);
    const auto last = divide(west + span + grid.quantum);
    const auto south = grid.y(Grid::latitude(projectedBounds.south - grid.quantum));
    const auto north = grid.y(Grid::latitude(projectedBounds.north + grid.quantum));
    const auto centerX = (first + last) / 2;
    const auto centerY = (south + north) / 2;
    std::vector<BasemapPage> result;
    result.reserve(std::min(limit, static_cast<std::size_t>((last - first + 1) * (north - south + 1))));
    const Bounds normalized{west - half, projectedBounds.south, west + span - half, projectedBounds.north};
    std::unordered_set<sqlite3_int64> repeatedLeaves;
    const auto select = [&](auto&& recurse, const BasemapPage& page, double offset, bool repeated) -> void {
        if (!page.bounds.valid() || result.size() >= limit) return;
        const Bounds translated{page.bounds.west + offset, page.bounds.south,
                                page.bounds.east + offset, page.bounds.north};
        if (!translated.intersects(normalized)) return;
        const auto id = grid.id(page);
        if (!source->splits.contains(id)) {
            if (!repeated || repeatedLeaves.insert(id).second) result.push_back(page);
            return;
        }
        for (unsigned quadrant = 0; quadrant < 4; ++quadrant) {
            recurse(recurse, grid.child(page, quadrant), offset, repeated);
        }
    };
    const auto append = [&](int x, int y) {
        if (x >= first && x <= last && y >= south && y <= north && result.size() < limit) {
            const auto column = (x % grid.width + grid.width) % grid.width;
            const auto copy = (x - column) / grid.width;
            const auto repeated = x - grid.width >= first || x + grid.width <= last;
            select(select, grid.page(column, y), copy * worldWidth, repeated);
        }
    };
    append(centerX, centerY);
    const auto furthest = std::max({centerX - first, last - centerX, centerY - south, north - centerY});
    for (int radius = 1; radius <= furthest && result.size() < limit; ++radius) {
        checkStop(stop);
        for (int x = std::max(first, centerX - radius); x <= std::min(last, centerX + radius); ++x) {
            append(x, centerY - radius);
            append(x, centerY + radius);
        }
        for (int y = std::max(south, centerY - radius + 1); y <= std::min(north, centerY + radius - 1); ++y) {
            append(centerX - radius, y);
            append(centerX + radius, y);
        }
    }
    return result;
}

Chart BasemapMeshStore::read(const BasemapPage& page, const ResourceManager* resources, std::stop_token stop,
    ChartCacheReadStatistics* statistics) const {
    if (statistics) *statistics = {};
    checkStop(stop);
    const auto& source = impl_->sources[levelIndex(page.resolution)];
    if (!source) throw std::invalid_argument("Unavailable basemap mesh resolution");
    const Grid grid(page.resolution, source->metadata.formatVersion);
    if (page.x < 0 || page.x >= grid.width || page.y < 0 || page.y >= grid.height ||
        !page.bounds.valid() || grid.page(page.x, page.y, page.subdivision).bounds != page.bounds ||
        source->splits.contains(grid.id(page))) {
        throw std::invalid_argument("Invalid or unavailable basemap mesh page");
    }
    // The connection and SQLite page cache stay with the immutable
    // generation. Readers of different levels proceed independently.
    std::unique_lock lock(source->mutex, std::defer_lock);
    while (!lock.try_lock_for(std::chrono::milliseconds(5))) checkStop(stop);
    checkStop(stop);
    const auto id = grid.id(page);
    Query info(*source->db, "SELECT vertices,frames,max_compressed FROM pages WHERE id=?1");
    info.bind(1, id);
    std::size_t vertexCount{}, frameCount{}, maxCompressed{};
    if (info.next()) {
        if (info.number(0) <= 0 || info.number(0) % 3 ||
            info.number(0) > static_cast<sqlite3_int64>(maxPageVertices) || info.number(1) <= 0 ||
            info.number(1) > info.number(0) / 3 || info.number(2) <= 0 || info.number(2) > (512U << 10)) {
            source->corrupt("Invalid basemap mesh page size");
        }
        vertexCount = static_cast<std::size_t>(info.number(0));
        frameCount = static_cast<std::size_t>(info.number(1));
        maxCompressed = static_cast<std::size_t>(info.number(2));
    } else {
        Query anyFrame(*source->db, "SELECT 1 FROM frames WHERE id=?1 LIMIT 1");
        anyFrame.bind(1, id);
        if (anyFrame.next()) source->corrupt("Basemap mesh frame has no page metadata");
    }
    Chart result{};
    if (resources) {
        const auto bytes = (vertexCount + 6) * sizeof(LocalPosition) + 2 * sizeof(Tile) + sizeof(Chart) + 256;
        auto reservation = resources->tryReserve(ResourceKind::decodedBasemap, bytes);
        if (!reservation) throw ResourcePressure("Decoded basemap mesh budget");
        result.managedMemory = std::make_shared<ResourceReservation>(std::move(*reservation));
    }
    result.name = "OSM basemap";
    result.bounds = page.bounds;
    const auto origin = grid.origin(page.bounds);
    result.tiles.reserve(vertexCount ? 2 : 1);
    result.tiles.push_back(waterTile(page.bounds, origin));
    if (!vertexCount) return result;
    ResourceReservation temporary;
    if (resources) {
        const auto bytes = maxCompressed * 2 + std::min(maxFrameVertices, vertexCount) * sizeof(Position) + (128U << 10);
        auto reservation = resources->tryReserve(ResourceKind::basemapTemporary, bytes);
        if (!reservation) throw ResourcePressure("Basemap mesh decompression workspace");
        temporary = std::move(*reservation);
    }
    Tile land{};
    land.origin = origin;
    land.bounds = page.bounds;
    land.layer = ChartLayer::basemapLand;
    land.order = 1;
    auto& positions = land.vertices.uniform(paletteToken(basemapLandPaletteIndex));
    positions.reserve(vertexCount);
    Query frames(*source->db, "SELECT ordinal,vertices,checksum,payload FROM frames WHERE id=?1 AND length(payload)<=?2"
                             " ORDER BY ordinal");
    frames.bind(1, id);
    frames.bind(2, static_cast<sqlite3_int64>(maxCompressed));
    std::size_t decodedFrames{};
    while (frames.next()) {
        checkStop(stop);
        const auto ordinal = frames.number(0);
        const auto count = frames.number(1);
        const auto payload = frames.bytes(3);
        if (ordinal < 0 || count <= 0 || count % 3 || count > static_cast<sqlite3_int64>(maxFrameVertices) ||
            static_cast<std::size_t>(count) > vertexCount - land.vertices.size() || payload.empty() ||
            frames.number(2) != frameChecksum(id, ordinal, static_cast<std::size_t>(count), payload)) {
            source->corrupt("Corrupt basemap mesh frame");
        }
        std::vector<std::uint8_t> decoded;
        try {
            decoded = zstdDecompress(payload, static_cast<std::size_t>(count) * sizeof(Position));
        } catch (const std::runtime_error&) {
            source->corrupt("Invalid compressed basemap mesh frame");
        }
        for (std::size_t offset = 0; offset < decoded.size(); offset += sizeof(Position)) {
            Position position;
            std::memcpy(&position, decoded.data() + offset, sizeof(position));
            const auto x = static_cast<double>(position.x) * grid.quantum;
            const auto y = static_cast<double>(position.y) * grid.quantum;
            if (x < page.bounds.west - origin.x || x > page.bounds.east - origin.x ||
                y < page.bounds.south - origin.y || y > page.bounds.north - origin.y) {
                source->corrupt("Basemap mesh vertex is outside its partition");
            }
            positions.push_back({static_cast<float>(x), static_cast<float>(y)});
        }
        ++decodedFrames;
        if (statistics) statistics->compressedBytesRead += payload.size();
    }
    if (decodedFrames != frameCount || land.vertices.size() != vertexCount) {
        source->corrupt("Truncated basemap mesh page");
    }
    if (statistics) statistics->tileFramesRead = decodedFrames;
    result.tiles.push_back(std::move(land));
    return result;
}

} // namespace chart
