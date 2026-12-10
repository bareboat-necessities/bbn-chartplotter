/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "core/chart.hpp"
#include "enc/portrayal_sqlite.hpp"

#include <geos_c.h>

#include <cmath>
#include <functional>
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
        : stop_(stop), context_(GEOS_init_r(), GEOS_finish_r),
          db_(directory / "coverage.sqlite", stop, R"sql(
              BEGIN;
              CREATE TABLE coverage(id INTEGER PRIMARY KEY, included INTEGER, w REAL, s REAL, e REAL, n REAL, geometry BLOB);
              CREATE VIRTUAL TABLE coverageBounds USING rtree(id,w,e,s,n);
          )sql"),
          insert_(db_.get(), "INSERT INTO coverage(included,w,s,e,n,geometry) VALUES(?,?,?,?,?,?)"),
          index_(db_.get(), "INSERT INTO coverageBounds VALUES(?,?,?,?,?)") {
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
        std::size_t bytes{};
        const auto free = [context](std::uint8_t* data) { GEOSFree_r(context, data); };
        const std::unique_ptr<std::uint8_t, decltype(free)> encoded(GEOSGeomToWKB_buf_r(context, geometry, &bytes), free);
        if (!encoded) throw std::runtime_error("Cannot stage ENC coverage geometry");
        const auto [w, s, e, n] = bounds;
        insert_.run(included, w, s, e, n, std::span<const std::uint8_t>(encoded.get(), bytes));
        index_.run(sqlite3_last_insert_rowid(db_.get()), w, e, s, n);
    }

    void replay(double span, const std::function<void(GEOSContextHandle_t, const GEOSGeometry*)>& consume) const {
        if (!(span > 0) || !std::isfinite(span)) throw std::invalid_argument("Invalid ENC coverage block size");
        const auto ctx = context_.get();
        Statement included(db_.get(), "SELECT id,w,s,e,n,geometry FROM coverage WHERE included=1 ORDER BY id");
        Statement overlaps(db_.get(), R"sql(
            SELECT p.geometry FROM coverageBounds AS r JOIN coverage AS p ON p.id=r.id
            WHERE (p.included=0 OR p.id<?) AND r.e>=? AND r.w<=? AND r.n>=? AND r.s<=?
            ORDER BY p.id
        )sql");
        while (included.next()) {
            const Bounds bounds{included.real(1), included.real(2), included.real(3), included.real(4)};
            const auto area = decode(included.blob(5));
            for (double y = bounds.south; y < bounds.north; y += span) {
                for (double x = bounds.west; x < bounds.east; x += span) {
                    if (stop_.stop_requested()) throw std::runtime_error("ENC coverage preparation canceled");
                    const Bounds block{x, y, std::min(x + span, bounds.east), std::min(y + span, bounds.north)};
                    auto rectangle = handle(GEOSGeom_createRectangle_r(ctx, block.west, block.south, block.east, block.north));
                    if (!rectangle) throw std::runtime_error("Cannot create ENC coverage block");
                    auto part = handle(GEOSIntersection_r(ctx, area.get(), rectangle.get()));
                    if (!part) throw std::runtime_error("Cannot clip ENC coverage geometry");
                    overlaps.bind(included.integer(0), block.west, block.east, block.south, block.north);
                    while (GEOSisEmpty_r(ctx, part.get()) != 1 && overlaps.next()) {
                        if (stop_.stop_requested()) throw std::runtime_error("ENC coverage preparation canceled");
                        const auto cut = decode(overlaps.blob(0));
                        part = handle(GEOSDifference_r(ctx, part.get(), cut.get()));
                        if (!part) throw std::runtime_error("Cannot subtract ENC coverage geometry");
                    }
                    if (GEOSisEmpty_r(ctx, part.get()) != 1) consume(ctx, part.get());
                }
            }
        }
    }

private:
    [[nodiscard]] Geometry handle(GEOSGeometry* geometry) const { return Geometry(geometry, {context_.get()}); }

    [[nodiscard]] Geometry decode(std::span<const std::uint8_t> bytes) const {
        auto geometry = handle(GEOSGeomFromWKB_buf_r(context_.get(), bytes.data(), bytes.size()));
        if (!geometry) throw std::runtime_error("Cannot replay ENC coverage geometry");
        return geometry;
    }

    std::stop_token stop_;
    std::unique_ptr<std::remove_pointer_t<GEOSContextHandle_t>, decltype(&GEOS_finish_r)> context_;
    portrayal_sqlite::Database db_;
    Statement insert_;
    Statement index_;
};

} // namespace chart
