/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "relief/loading/detail.hpp"

namespace chart {

namespace relief_loader_detail {

bool coveredByCharts(Bounds target, std::span<const ReliefCoverageTile> coverage, std::stop_token stop) {
    Bounds available;
    for (const auto& [tile, shift] : coverage) {
        if (stop.stop_requested()) return false;
        const Bounds shifted{tile->bounds.west + shift, tile->bounds.south,
                             tile->bounds.east + shift, tile->bounds.north};
        if (shifted.intersects(target)) available.merge(shifted);
    }
    if (!available.contains(target)) return false;
    // Stop when proving complete coverage would be expensive. The renderer
    // still masks regional detail with the exact chart fills in that case.
    constexpr std::size_t triangleLimit = 128;
    constexpr std::size_t scanLimit = 4096;
    std::size_t scanned{};
    const auto center = target.center();
    const Bounds local{target.west - center.x, target.south - center.y,
                       target.east - center.x, target.north - center.y};
    const std::unique_ptr<GEOSContextHandle_HS, decltype(&GEOS_finish_r)> context(GEOS_init_r(), GEOS_finish_r);
    if (!context) return false;
    const auto ctx = context.get();
    const auto destroy = [ctx](GEOSGeometry* geometry) { GEOSGeom_destroy_r(ctx, geometry); };
    using Geometry = std::unique_ptr<GEOSGeometry, decltype(destroy)>;
    std::vector<Geometry> triangles;

    for (const auto& [tile, shift] : coverage) {
        if (!tile->bounds.intersects({target.west - shift, target.south, target.east - shift, target.north})) {
            continue;
        }
        const Point offset{tile->origin.x + shift - center.x, tile->origin.y - center.y};
        for (std::size_t i = 0; i + 2 < tile->vertices.size(); i += 3) {
            if (++scanned > scanLimit) return false;
            const auto& a = tile->vertices[i];
            const auto& b = tile->vertices[i + 1];
            const auto& c = tile->vertices[i + 2];
            const Bounds box{offset.x + std::min({a.x, b.x, c.x}), offset.y + std::min({a.y, b.y, c.y}),
                             offset.x + std::max({a.x, b.x, c.x}), offset.y + std::max({a.y, b.y, c.y})};
            if (box.west >= local.east || box.east <= local.west ||
                box.south >= local.north || box.north <= local.south) continue;
            if (triangles.size() == triangleLimit) return false;
            const std::array coords{offset.x + a.x, offset.y + a.y, offset.x + b.x, offset.y + b.y,
                                    offset.x + c.x, offset.y + c.y, offset.x + a.x, offset.y + a.y};
            auto* sequence = GEOSCoordSeq_copyFromBuffer_r(ctx, coords.data(), 4, 0, 0);
            if (!sequence) return false;
            auto* ring = GEOSGeom_createLinearRing_r(ctx, sequence);
            if (!ring) return false;
            Geometry triangle(GEOSGeom_createPolygon_r(ctx, ring, nullptr, 0), destroy);
            if (!triangle) return false;
            triangles.push_back(std::move(triangle));
        }
    }
    if (triangles.empty()) return false;
    const Geometry region(GEOSGeom_createRectangle_r(ctx, local.west, local.south, local.east, local.north), destroy);
    if (!region) return false;
    if (triangles.size() == 1) return GEOSCovers_r(ctx, triangles.front().get(), region.get()) == 1;

    std::vector<GEOSGeometry*> parts;
    parts.reserve(triangles.size());
    for (auto& triangle : triangles) parts.push_back(triangle.release());
    const Geometry collection(GEOSGeom_createCollection_r(ctx, GEOS_MULTIPOLYGON, parts.data(),
        static_cast<unsigned int>(parts.size())), destroy);
    if (!collection) return false;
    const Geometry united(GEOSUnaryUnion_r(ctx, collection.get()), destroy);
    return united && GEOSCovers_r(ctx, united.get(), region.get()) == 1;
}

} // namespace relief_loader_detail

void ReliefLoader::Impl::requestCoverageProof(double viewX) {
    cancelCoverageProof();
    if (visible_.empty() || visibleCoverage_.empty()) return;

    coverageStop_ = {};
    const auto stop = coverageStop_.get_token();
    const auto answer = std::make_shared<std::promise<std::vector<ReliefTile>>>();
    coverageJob_ = preparation_.tryPostTracked(Priority::shownRelief,
        [owners = chartOwners_, coverage = visibleCoverage_, tiles = visible_, viewX, stop, answer,
         wake = wake_, wakeGate = coverageWakeGate_] {
            // The owners retain the immutable tiles across deactivation.
            (void)owners;
            std::vector<ReliefTile> covered;
            try {
                for (const auto id : tiles) {
                    if (stop.stop_requested()) break;
                    auto target = reliefTileBounds(id);
                    const auto shift = std::round((viewX - target.center().x) / worldWidth) * worldWidth;
                    target.west += shift;
                    target.east += shift;
                    if (coveredByCharts(target, coverage, stop)) covered.push_back(id);
                }
            } catch (const std::bad_alloc&) {
                covered.clear();
            }
            answer->set_value(std::move(covered));
            const std::lock_guard lock(*wakeGate);
            if (wake && !stop.stop_requested()) wake();
        });
    if (coverageJob_) coverageResult_ = answer->get_future().share();
}

void ReliefLoader::Impl::applyCoverageProof() {
    if (!coverageResult_.valid() || coverageResult_.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
        return;
    }
    const auto& covered = coverageResult_.get();
    for (const auto id : covered) {
        if (auto found = tiles_.find(id); found != tiles_.end() && !std::exchange(found->second->charted, true)) {
            terrainInputsDirty_ = true;
            if (viewportOnly_) stopTransfers(*found->second);
        }
    }
    coverageResult_ = {};
    coverageJob_.reset();
    publish();
}

void ReliefLoader::Impl::cancelCoverageProof() {
    {
        const std::lock_guard lock(*coverageWakeGate_);
        coverageStop_.request_stop();
    }
    if (const auto job = std::exchange(coverageJob_, std::nullopt)) preparation_.cancelQueued(*job);
    coverageResult_ = {};
}

} // namespace chart
