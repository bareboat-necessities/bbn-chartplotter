/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "portrayal/native_enc/detail.hpp"

namespace chart {

namespace native_enc_detail {

void VertexBatch::spillTo(std::filesystem::path path, std::size_t* remaining, std::optional<StagedFile>* spill) {
    path_ = std::move(path);
    remaining_ = remaining;
    spill_ = spill;
}

void VertexBatch::push_back(ChartVertex vertex) {
    vertices_.push_back(vertex);
    ++size_;
    if (!path_.empty() && vertices_.size() == batchSize) flush();
}

void VertexBatch::append(std::span<const ChartVertex> vertices) {
    size_ += vertices.size();
    if (path_.empty()) {
        vertices_.insert(vertices_.end(), vertices.begin(), vertices.end());
        return;
    }
    while (!vertices.empty()) {
        const auto count = std::min(batchSize - vertices_.size(), vertices.size());
        const auto batch = vertices.first(count);
        vertices_.insert(vertices_.end(), batch.begin(), batch.end());
        if (vertices_.size() == batchSize) flush();
        vertices = vertices.subspan(count);
    }
}

void VertexBatch::replay(const std::function<void(std::span<const ChartVertex>)>& consume, std::stop_token stop) {
    if (!consume) return;
    const auto publish = [&](std::span<const ChartVertex> vertices) {
        checkPortrayalStop(stop);
        consume(vertices);
        checkPortrayalStop(stop);
    };
    for (const auto& batch : prefix_) publish(batch);
    if (!stream_.is_open()) {
        if (!vertices_.empty()) publish(vertices_);
        return;
    }
    stream_.close();
    std::ifstream input(path_, std::ios::binary);
    input.exceptions(std::ios::badbit | std::ios::failbit);
    const auto written = size_ - vertices_.size() - prefix_.size() * batchSize;
    std::vector<ChartVertex> batch(batchSize);
    auto packed = std::make_unique_for_overwrite<char[]>(batchBytes);
    for (std::size_t offset = 0; offset < written; offset += batchSize) {
        checkPortrayalStop(stop);
        std::uint32_t length{};
        input.read(reinterpret_cast<char*>(&length), sizeof(length));
        if (!length) {
            input.read(reinterpret_cast<char*>(batch.data()), batchBytes);
        } else {
            if (length >= batchBytes) throw std::runtime_error("Invalid ENC vertex block length");
            input.read(packed.get(), length);
            if (ZSTD_decompress(batch.data(), batchBytes, packed.get(), length) != batchBytes) {
                throw std::runtime_error("Invalid compressed ENC vertex block");
            }
        }
        publish(batch);
    }
    if (!vertices_.empty()) publish(vertices_);
}

void VertexBatch::flush() {
    if (!stream_.is_open()) {
        constexpr auto bytes = batchSize * sizeof(ChartVertex);
        if (remaining_ && *remaining_ >= bytes) {
            prefix_.emplace_back(vertices_.begin(), vertices_.end());
            *remaining_ -= bytes;
            vertices_.clear();
            return;
        }
        auto mode = std::ios::binary | std::ios::trunc;
        if (spill_) {
            // An earlier, larger area may leave bytes after this one's.
            // replay() reads only as many blocks as were written.
            if (!*spill_) spill_->emplace(path_);
            path_ = (*spill_)->path();
            mode = StagedFile::streamMode;
        }
        stream_.exceptions(std::ios::badbit | std::ios::failbit);
        stream_.open(path_, mode);
    }
    // Only full batches reach disk. Store a raw block if compression
    // cannot shrink it. The bounded in-memory prefix needs no encoding.
    auto packed = std::make_unique_for_overwrite<char[]>(batchBytes);
    const auto size = ZSTD_compress(packed.get(), batchBytes, vertices_.data(), batchBytes, -3);
    const std::uint32_t length = size < batchBytes ? static_cast<std::uint32_t>(size) : 0;
    stream_.write(reinterpret_cast<const char*>(&length), sizeof(length));
    if (length) stream_.write(packed.get(), length);
    else stream_.write(reinterpret_cast<const char*>(vertices_.data()), batchBytes);
    vertices_.clear();
}

bool DepthArea::crosses(const GEOSGeometry* hazard, bool is_point) {
    const auto context = shape.get_deleter().context;
    if (!prepared) {
        prepared.reset(GEOSPrepare_r(context, shape.get()));
    }
    if (!prepared) {
        return is_point ? GEOSCovers_r(context, shape.get(), hazard) == 1
                        : GEOSRelatePattern_r(context, shape.get(), hazard, "T********") == 1;
    }
    if (is_point) {
        return GEOSPreparedCovers_r(context, prepared.get(), hazard) == 1;
    }
    // A non-point hazard must enter the area's interior. Merely touching
    // the boundary should not make it a hazard in a different depth band.
    if (GEOSPreparedIntersects_r(context, prepared.get(), hazard) != 1) {
        return false;
    }
    if (GEOSPreparedContainsProperly_r(context, prepared.get(), hazard) == 1) {
        return true;
    }
    return GEOSRelatePattern_r(context, shape.get(), hazard, "T********") == 1;
}

DepthSpool::DepthSpool(const std::filesystem::path& path, GEOSContextHandle_t context, std::stop_token stop)
    : context_(context), stop_(stop) {
    sqlite3* database{};
    const auto status = sqlite3_open_v2(chart::platform::narrow(path).c_str(), &database, SQLITE_OPEN_CREATE | SQLITE_OPEN_READWRITE,
                                        nullptr);
    database_.reset(database);
    if (status != SQLITE_OK) fail();
    sqlite3_progress_handler(database_.get(), 1'000, [](void* context) -> int {
        return static_cast<const std::stop_token*>(context)->stop_requested();
    }, &stop_);
    // The same connection reads these private rows. Only spill pages
    // beyond the cache budget and discard the transaction on close.
    execute("PRAGMA cache_size=-512; PRAGMA temp_store=FILE; PRAGMA journal_mode=OFF; BEGIN;"
            "CREATE TABLE depths(id INTEGER PRIMARY KEY, depth REAL, wkb BLOB);"
            "CREATE VIRTUAL TABLE extents USING rtree(id, west, east, south, north);");
    writeShape_ = prepare("INSERT INTO depths(depth, wkb) VALUES(?, ?)");
    writeExtent_ = prepare("INSERT INTO extents VALUES(?, ?, ?, ?, ?)");
    query_ = prepare("SELECT depths.id, depths.depth FROM extents JOIN depths USING(id)"
                     " WHERE west<=? AND east>=? AND south<=? AND north>=? ORDER BY depths.depth DESC");
    readShape_ = prepare("SELECT wkb FROM depths WHERE id=?");
}

void DepthSpool::add(const GEOSGeometry* shape, double depth) {
    const auto extent = envelope(shape);
    if (!extent) return;
    std::size_t length{};
    const auto release = [context = context_](unsigned char* bytes) { GEOSFree_r(context, bytes); };
    const std::unique_ptr<unsigned char, decltype(release)> wkb(
        GEOSGeomToWKB_buf_r(context_, shape, &length), release);
    if (!wkb) throw std::runtime_error("Cannot encode ENC depth geometry");
    auto* shapeSql = writeShape_.get();
    check(sqlite3_bind_double(shapeSql, 1, depth));
    check(sqlite3_bind_blob64(shapeSql, 2, wkb.get(), length, SQLITE_STATIC));
    complete(shapeSql);
    auto* extentSql = writeExtent_.get();
    check(sqlite3_bind_int64(extentSql, 1, sqlite3_last_insert_rowid(database_.get())));
    for (std::size_t i = 0; i < extent->size(); ++i) {
        check(sqlite3_bind_double(extentSql, i + 2, (*extent)[i]));
    }
    complete(extentSql);
}

namespace {

// Whether a polygon in WKB of this host covers a point. Large areas are read in
// place. To decode and analyse one for each rock took most of the time of a rocky chart.
class PolygonScan {
public:
    PolygonScan(GEOSContextHandle_t context, std::span<const unsigned char> wkb, const GEOSGeometry* point)
        : context_(context), wkb_(wkb) {
        if (GEOSGeomGetX_r(context, point, &x_) != 1 || GEOSGeomGetY_r(context, point, &y_) != 1) throw std::runtime_error("Invalid ENC hazard");
    }

    bool covers() {
        take<unsigned char>(); // Byte order.
        const auto type = take<std::uint32_t>();
        if (type == multiPolygon) {
            for (auto count = take<std::uint32_t>(); count > 0; --count) if (covers()) return true;
            return false;
        }
        if (type != polygon) throw std::runtime_error("Invalid ENC depth geometry");
        bool inside = false, boundary = false, hole = false;
        for (std::uint32_t ring{}, rings = take<std::uint32_t>(); ring < rings; ++ring) {
            const auto side = locate();
            boundary |= side == 0;
            (ring == 0 ? inside : hole) |= side > 0;
        }
        return boundary || (inside && !hole);
    }

private:
    static constexpr std::uint32_t polygon = 3, multiPolygon = 6;

    template<class T>
    T take() {
        T value;
        if (wkb_.size() - at_ < sizeof(T)) throw std::runtime_error("Invalid ENC depth geometry");
        std::memcpy(&value, wkb_.data() + at_, sizeof(T));
        at_ += sizeof(T);
        return value;
    }

    // 1 inside the next ring, 0 on it and -1 outside. Counts the edges that a ray to the east crosses.
    int locate() {
        bool on = false, odd = false;
        double x1{}, y1{};
        for (std::uint32_t i{}, count = take<std::uint32_t>(); i < count; ++i) {
            const auto x2 = take<double>(), y2 = take<double>();
            if (x2 == x_ && y2 == y_) on = true;
            if (i > 0 && (x1 >= x_ || x2 >= x_)) {
                if (y1 == y_ && y2 == y_) {
                    on |= std::min(x1, x2) <= x_ && x_ <= std::max(x1, x2);
                } else if ((y1 > y_) != (y2 > y_)) {
                    const auto side = GEOSOrientationIndex_r(context_, x1, y1, x2, y2, x_, y_);
                    on |= side == 0;
                    odd ^= (y2 < y1 ? -side : side) > 0;
                }
            }
            x1 = x2;
            y1 = y2;
        }
        return on ? 0 : odd ? 1 : -1;
    }

    GEOSContextHandle_t context_;
    std::span<const unsigned char> wkb_;
    std::size_t at_{};
    double x_{}, y_{};
};

} // namespace

std::optional<double> DepthSpool::deepest(const GEOSGeometry* hazard) {
    checkPortrayalStop(stop_);
    const auto extent = envelope(hazard);
    if (!extent) return {};
    auto* query = query_.get();
    check(sqlite3_bind_double(query, 1, (*extent)[1]));
    check(sqlite3_bind_double(query, 2, (*extent)[0]));
    check(sqlite3_bind_double(query, 3, (*extent)[3]));
    check(sqlite3_bind_double(query, 4, (*extent)[2]));
    const bool point = GEOSGeomTypeId_r(context_, hazard) == GEOS_POINT;
    std::optional<double> depth;
    int status{};
    while ((status = sqlite3_step(query)) == SQLITE_ROW) {
        checkPortrayalStop(stop_);
        const auto id = sqlite3_column_int64(query, 0);
        auto& entry = recentAreas_[static_cast<std::size_t>(id) % recentAreas_.size()];
        bool crosses = false;
        if (entry && entry->first == id) {
            crosses = entry->second.crosses(hazard, point);
        } else {
            auto* read = readShape_.get();
            check(sqlite3_bind_int64(read, 1, id));
            if (sqlite3_step(read) != SQLITE_ROW) fail();
            const auto* wkb = static_cast<const unsigned char*>(sqlite3_column_blob(read, 0));
            const auto length = sqlite3_column_bytes(read, 0);
            const bool large = length > 32 * 1024;
            GeosGeometry area(large && point ? nullptr : GEOSGeomFromWKB_buf_r(context_, wkb, length), GeosDeleter{context_});
            if (large && point) crosses = PolygonScan(context_, {wkb, static_cast<std::size_t>(length)}, hazard).covers();
            else if (!area) throw std::runtime_error("Cannot decode ENC depth geometry");
            else if (large) crosses = GEOSRelatePattern_r(context_, area.get(), hazard, "T********") == 1;
            check(sqlite3_reset(read));
            if (!large) {
                entry.emplace(id, DepthArea(std::move(area), sqlite3_column_double(query, 1)));
                crosses = entry->second.crosses(hazard, point);
            }
        }
        if (crosses) {
            depth = sqlite3_column_double(query, 1);
            break;
        }
    }
    if (status != SQLITE_ROW && status != SQLITE_DONE) fail();
    check(sqlite3_reset(query));
    checkPortrayalStop(stop_);
    return depth;
}

[[noreturn]] void DepthSpool::fail() const {
    checkPortrayalStop(stop_);
    throw std::runtime_error(std::string("ENC depth workspace: ") +
                             (database_ ? sqlite3_errmsg(database_.get()) : "cannot open"));
}

auto DepthSpool::prepare(const char* sql) const -> Statement {
    sqlite3_stmt* statement{};
    check(sqlite3_prepare_v2(database_.get(), sql, -1, &statement, nullptr));
    return Statement(statement, sqlite3_finalize);
}

void DepthSpool::complete(sqlite3_stmt* statement) const {
    if (sqlite3_step(statement) != SQLITE_DONE) fail();
    check(sqlite3_reset(statement));
    check(sqlite3_clear_bindings(statement));
}

std::optional<std::array<double, 4>> DepthSpool::envelope(const GEOSGeometry* shape) const {
    std::array<double, 4> result{};
    if (!GEOSGeom_getXMin_r(context_, shape, &result[0]) || !GEOSGeom_getXMax_r(context_, shape, &result[1]) ||
        !GEOSGeom_getYMin_r(context_, shape, &result[2]) || !GEOSGeom_getYMax_r(context_, shape, &result[3])) {
        return {};
    }
    return result;
}

void SurroundingDepths::area(GeosGeometry shape, double minimum) {
    // A non-finite DRVAL1 cannot rank a depth band.
    if (std::isfinite(minimum)) {
        if (!spoolPath_.empty()) {
            if (indexed_) return;
            // Community charts commonly have no measured depth bands.
            if (!spool_) spool_ = std::make_unique<DepthSpool>(spoolPath_, context_, stop_);
            spool_->add(shape.get(), minimum);
        } else {
            areas_.emplace_back(std::move(shape), minimum);
        }
    }
}

void SurroundingDepths::apply(std::vector<EncPoint>& points) {
    if (!spoolPath_.empty()) {
        for (const auto& hazard : hazards_) {
            annotateSpilled(points[hazard.symbol], hazard.shape.get());
        }
        hazards_.clear();
        return;
    }
    if (areas_.empty() || hazards_.empty()) {
        return;
    }
    const auto destroy = [context = context_](GEOSSTRtree* tree) {
        GEOSSTRtree_destroy_r(context, tree);
    };
    std::unique_ptr<GEOSSTRtree, decltype(destroy)> tree(GEOSSTRtree_create_r(context_, 10), destroy);
    if (!tree) {
        throw std::runtime_error("Cannot create the depth-area spatial index");
    }
    for (auto& area : areas_) {
        GEOSSTRtree_insert_r(context_, tree.get(), area.shape.get(), &area);
    }
    std::vector<DepthArea*> candidates;
    for (const auto& hazard : hazards_) {
        candidates.clear();
        GEOSSTRtree_query_r(context_, tree.get(), hazard.shape.get(), collect, &candidates);
        // The deepest crossed band wins, so test the deepest candidates first
        // and stop at the first area the hazard enters.
        std::ranges::sort(candidates, std::ranges::greater{}, &DepthArea::minimum);
        const bool is_point = GEOSGeomTypeId_r(context_, hazard.shape.get()) == GEOS_POINT;
        for (auto* area : candidates) {
            if (!area->crosses(hazard.shape.get(), is_point)) {
                continue;
            }
            annotate(points[hazard.symbol], area->minimum);
            break;
        }
    }
}

void SurroundingDepths::annotateSpilled(EncPoint& point, const GEOSGeometry* shape) {
    if (!spool_ || stated(point)) return;
    if (const auto depth = spool_->deepest(shape)) annotate(point, *depth);
}

// S-101 charts should state this depth themselves. Some do not.
bool SurroundingDepths::stated(const EncPoint& point) {
    return point.native_s101 && has(point, "SURROUNDING_DEPTH");
}

void SurroundingDepths::annotate(EncPoint& point, double minimum) {
    if (stated(point)) return;
    std::array<char, 64> decimal;
    const auto result = std::to_chars(decimal.data(), decimal.data() + decimal.size(), minimum);
    if (result.ec == std::errc{}) {
        add(point, "SURROUNDING_DEPTH", std::string(decimal.data(), result.ptr));
    }
}

} // namespace native_enc_detail

} // namespace chart
