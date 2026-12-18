/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "core/chart.hpp"
#include "enc/portrayal_sqlite.hpp"
#include "scheduler/resource_manager.hpp"

#include <geos_c.h>

#include <cmath>
#include <functional>
#include <numeric>
#include <optional>
#include <type_traits>

namespace chart {

// An exact, disk-backed union of projected ENC coverage polygons minus their
// exclusions. Each callback sees one block of one inclusion with earlier
// inclusions already removed, so duplicate coverage is never triangulated.
class CoverageSpool {
    using Statement = portrayal_sqlite::Statement;

    struct Deleter {
        GEOSContextHandle_t context;
        void operator()(GEOSGeometry* geometry) const { GEOSGeom_destroy_r(context, geometry); }
    };
    using Geometry = std::unique_ptr<GEOSGeometry, Deleter>;

public:
    CoverageSpool(const std::filesystem::path& directory, std::stop_token stop)
        : stop_(stop), context_(GEOS_init_r(), GEOS_finish_r), path_(directory / "coverage.sqlite") {
        if (!context_) throw std::runtime_error("Cannot initialize ENC coverage geometry");
    }

    void add(bool included, std::span<const std::uint8_t> bytes) {
        const auto ctx = context_.get();
        auto geometry = decode(bytes);
        if (GEOSisValid_r(ctx, geometry.get()) != 1) {
            geometry = handle(GEOSMakeValid_r(ctx, geometry.get()));
            if (!geometry) throw std::runtime_error("Cannot repair ENC coverage geometry");
        }
        add(included, ctx, geometry.get());
    }

    // Geometry already projected and made valid by the caller.
    void add(bool included, GEOSContextHandle_t context, const GEOSGeometry* geometry) {
        if (GEOSisEmpty_r(context, geometry) == 1) return;
        Bounds bounds;
        if (!GEOSGeom_getExtent_r(context, geometry, &bounds.west, &bounds.south, &bounds.east, &bounds.north) ||
            !bounds.valid()) {
            throw std::runtime_error("Cannot read ENC coverage bounds");
        }
        // OSEA has one rectangular coverage. Keep that case out of SQLite
        // and preserve its insertion order if a second part arrives.
        if (!db_ && !rectangle_ && included && GEOSGeomTypeId_r(context, geometry) == GEOS_POLYGON &&
            GEOSGetNumCoordinates_r(context, geometry) == 5) {
            const auto box = rectangle(bounds);
            if (GEOSEquals_r(context, geometry, box.get()) == 1) {
                rectangle_ = bounds;
                return;
            }
        }
        if (!db_) {
            db_.emplace(path_, stop_, R"sql(
                BEGIN;
                CREATE TABLE coverage(id INTEGER PRIMARY KEY, included INTEGER, w REAL, s REAL, e REAL, n REAL, geometry BLOB);
                CREATE VIRTUAL TABLE coverageBounds USING rtree(id,w,e,s,n);
            )sql");
            insert_.emplace(db_->get(), "INSERT INTO coverage(included,w,s,e,n,geometry) VALUES(?,?,?,?,?,?)");
            index_.emplace(db_->get(), "INSERT INTO coverageBounds VALUES(?,?,?,?,?)");
            if (rectangle_) {
                store(true, context_.get(), rectangle(*rectangle_).get(), *rectangle_);
                rectangle_.reset();
            }
        }
        store(included, context, geometry, bounds);
    }

    void replay(double span, const std::function<void(GEOSContextHandle_t, const GEOSGeometry*)>& consume) const {
        if (!(span > 0) || !std::isfinite(span)) throw std::invalid_argument("Invalid ENC coverage block size");
        checkStop();
        if (rectangle_) {
            blocks(*rectangle_, span, [&](Bounds block) {
                const auto box = rectangle(block);
                consume(context_.get(), box.get());
            });
            checkStop();
            return;
        }
        if (!db_) return;
        Statement included(db_->get(), "SELECT id,w,s,e,n,geometry FROM coverage WHERE included=1 ORDER BY id");
        Statement overlaps(db_->get(), R"sql(
            SELECT p.id FROM coverageBounds AS r JOIN coverage AS p ON p.id=r.id
            WHERE (p.included=0 OR p.id<?) AND r.e>=? AND r.w<=? AND r.n>=? AND r.s<=?
            ORDER BY p.id
        )sql");
        Statement readCut(db_->get(), "SELECT geometry FROM coverage WHERE id=?");
        while (included.next()) {
            checkStop();
            const Bounds bounds{included.real(1), included.real(2), included.real(3), included.real(4)};
            const auto area = decode(included.blob(5));
            blocks(bounds, span, [&](Bounds block) {
                replayBlock(area.get(), included.integer(0), block, overlaps, readCut, consume, 0);
            });
        }
        checkStop();
    }

private:
    [[nodiscard]] Geometry rectangle(Bounds bounds) const {
        auto result = handle(GEOSGeom_createRectangle_r(context_.get(), bounds.west, bounds.south, bounds.east, bounds.north));
        if (!result) throw std::runtime_error("Cannot create ENC coverage block");
        return result;
    }

    void blocks(Bounds bounds, double span, const auto& visit) const {
        for (double y = bounds.south; y < bounds.north;) {
            const auto north = std::min(y + span, bounds.north);
            if (north <= y) throw ResourcePressure("ENC coverage block cannot be subdivided");
            for (double x = bounds.west; x < bounds.east;) {
                const auto east = std::min(x + span, bounds.east);
                if (east <= x) throw ResourcePressure("ENC coverage block cannot be subdivided");
                checkStop();
                visit(Bounds{x, y, east, north});
                x = east;
            }
            y = north;
        }
    }

    void store(bool included, GEOSContextHandle_t context, const GEOSGeometry* geometry, Bounds bounds) {
        std::size_t bytes{};
        const auto free = [context](std::uint8_t* data) { GEOSFree_r(context, data); };
        const std::unique_ptr<std::uint8_t, decltype(free)> encoded(GEOSGeomToWKB_buf_r(context, geometry, &bytes), free);
        if (!encoded) throw std::runtime_error("Cannot stage ENC coverage geometry");
        const auto [w, s, e, n] = bounds;
        insert_->run(included, w, s, e, n, std::span<const std::uint8_t>(encoded.get(), bytes));
        index_->run(sqlite3_last_insert_rowid(db_->get()), w, e, s, n);
    }

    // GEOS allocates additional topology and triangulation geometry for each
    // coordinate. Cap both the retained part and the possible pairwise work
    // of a difference before running it.
    static constexpr int maxBlockCoordinates = 2'048;
    static constexpr int maxOverlayPairs = 16'384;
    static constexpr unsigned maxSubdivisions = 20;
    using Consumer = std::function<void(GEOSContextHandle_t, const GEOSGeometry*)>;

    void checkStop() const {
        if (stop_.stop_requested()) throw std::runtime_error("ENC coverage preparation canceled");
    }

    [[nodiscard]] int coordinateCount(const GEOSGeometry* geometry) const {
        const auto count = GEOSGetNumCoordinates_r(context_.get(), geometry);
        if (count < 0) throw std::runtime_error("Cannot count ENC coverage coordinates");
        return count;
    }

    [[nodiscard]] Geometry clip(const GEOSGeometry* geometry, const GEOSGeometry* rectangle) const {
        auto clipped = handle(GEOSIntersection_r(context_.get(), geometry, rectangle));
        if (!clipped) throw std::runtime_error("Cannot clip ENC coverage geometry");
        return clipped;
    }

    [[nodiscard]] std::optional<Geometry> blockPart(const GEOSGeometry* area, sqlite3_int64 id, Bounds block,
                                                      Statement& overlaps, Statement& readCut) const {
        const auto ctx = context_.get();
        const auto box = rectangle(block);
        auto part = clip(area, box.get());
        auto partCount = coordinateCount(part.get());
        if (partCount > maxBlockCoordinates) return {};
        overlaps.bind(id, block.west, block.east, block.south, block.north);
        while (partCount != 0 && overlaps.next()) {
            checkStop();
            readCut.bind(overlaps.integer(0));
            if (!readCut.next()) throw std::runtime_error("Cannot read ENC coverage exclusion");
            auto cut = decode(readCut.blob(0));
            const auto cutFits = [&](int count) {
                return count <= maxBlockCoordinates && count <= maxOverlayPairs / partCount;
            };
            if (!cutFits(coordinateCount(cut.get()))) {
                cut = clip(cut.get(), box.get());
                if (!cutFits(coordinateCount(cut.get()))) return {};
            }
            checkStop();
            part = handle(GEOSDifference_r(ctx, part.get(), cut.get()));
            if (!part) throw std::runtime_error("Cannot subtract ENC coverage geometry");
            partCount = coordinateCount(part.get());
            if (partCount > maxBlockCoordinates) return {};
        }
        return part;
    }

    void replayBlock(const GEOSGeometry* area, sqlite3_int64 id, Bounds block, Statement& overlaps,
                     Statement& readCut, const Consumer& consume, unsigned level) const {
        checkStop();
        if (auto part = blockPart(area, id, block, overlaps, readCut)) {
            checkStop();
            if (GEOSisEmpty_r(context_.get(), part->get()) != 1) consume(context_.get(), part->get());
            return;
        }
        if (level == maxSubdivisions) throw ResourcePressure("ENC coverage block exceeds the preparation working set");
        auto lower = block;
        auto upper = block;
        if (block.east - block.west >= block.north - block.south) {
            const auto middle = std::midpoint(block.west, block.east);
            if (middle <= block.west || middle >= block.east) {
                throw ResourcePressure("ENC coverage block cannot be subdivided");
            }
            lower.east = upper.west = middle;
        } else {
            const auto middle = std::midpoint(block.south, block.north);
            if (middle <= block.south || middle >= block.north) {
                throw ResourcePressure("ENC coverage block cannot be subdivided");
            }
            lower.north = upper.south = middle;
        }
        replayBlock(area, id, lower, overlaps, readCut, consume, level + 1);
        replayBlock(area, id, upper, overlaps, readCut, consume, level + 1);
    }

    [[nodiscard]] Geometry handle(GEOSGeometry* geometry) const { return Geometry(geometry, {context_.get()}); }

    [[nodiscard]] Geometry decode(std::span<const std::uint8_t> bytes) const {
        auto geometry = handle(GEOSGeomFromWKB_buf_r(context_.get(), bytes.data(), bytes.size()));
        if (!geometry) throw std::runtime_error("Cannot replay ENC coverage geometry");
        return geometry;
    }

    std::stop_token stop_;
    std::unique_ptr<std::remove_pointer_t<GEOSContextHandle_t>, decltype(&GEOS_finish_r)> context_;
    std::filesystem::path path_;
    std::optional<Bounds> rectangle_;
    std::optional<portrayal_sqlite::Database> db_;
    std::optional<Statement> insert_, index_;
};

} // namespace chart
