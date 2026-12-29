/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "terrain/terrain_canvas.hpp"
#include "charts/basemap_runtime.hpp"
#include "charts/pack_roots.hpp"
#include "core/coordinates.hpp"
#include "terrain/terrain_store.hpp"

#include "scheduler/resource_manager.hpp"
#include "scheduler/worker_pool.hpp"
#include "terrain/chart_surface.hpp"
#include "terrain/packed_depth.hpp"
#include "terrain/lake_outlines.hpp"
#include "terrain/regional_terrain.hpp"
#include "terrain/regional_terrain_store.hpp"
#include "terrain/terrain_source.hpp"
#include "terrain/terrain_lod.hpp"
#include "terrain/terrain_trace.hpp"

#include <algorithm>
#include <atomic>
#include <charconv>
#include <condition_variable>
#include <cstdlib>
#include <future>
#include <map>
#include <mutex>
#include <string_view>
#include <utility>

namespace chart {
namespace {

double projectedErrorPixels() {
    constexpr double defaultPixels = 0.25;
    const auto* value = std::getenv("CHART_API_TERRAIN_PROJECTED_ERROR_PIXELS");
    if (!value) return defaultPixels;
    const std::string_view text(value);
    const auto end = text.data() + text.size();
    double pixels{};
    const auto parsed = std::from_chars(text.data(), end, pixels);
    return parsed.ec == std::errc{} && parsed.ptr == end && pixels >= 0 && pixels <= 2 ? pixels : defaultPixels;
}

class CanvasTerrainSource {
public:
    explicit CanvasTerrainSource(const TerrainCanvasOptions& options)
        : world_(options.cacheDirectory, {}, options.resources),
          inventory_(options.cacheDirectory, readableReliefProviders(options.providers)),
          regional_(options.cacheDirectory, options.resources), wake_(options.wake) {}

    std::vector<TerrainTileId> registerSources(const RegionalReliefCoverage& coverage) {
        const terrain_trace::Scope trace("regional_source_registration");
        return inventory_.registerSources(coverage);
    }

    std::vector<TerrainTileId> detailDomains(Bounds viewport) const {
        const terrain_trace::Scope trace("viewport_source_inventory_query");
        return inventory_.detailDomains(viewport);
    }

    std::vector<TerrainTileId> refresh(std::stop_token stop) {
        const terrain_trace::Scope trace("source_inventory_refresh");
        (void)world_.refresh(stop);
        return inventory_.refresh(stop);
    }
    std::uint64_t worldRevision() const { return world_.revision(); }
    double availableWorldResolution() const { return world_.availableResolutionMetres(); }
    std::shared_ptr<const TerrainErrorCertificates> errorCertificates() const { return world_.errorCertificates(); }
    void setSurface(std::shared_ptr<const ChartSurface> surface) { surface_.store(std::move(surface)); }
    bool certificateEligible(TerrainTileId id) const {
        return !lakeOverlayPossible(id) && !inventory_.mayContribute(id) && !surface_.load()->intersects(id);
    }
    void recordErrorCertificate(const HeightTile& tile, const TerrainSurfaceApproximation& error) {
        if (!lakeOverlayPossible(tile.id)) world_.recordErrorCertificate(tile, error);
    }
    std::shared_ptr<const HeightTile> packagedRoot() const { return packagedRoot_.load(); }
    void releasePackagedRoot() { packagedRoot_.store({}); }

    std::shared_ptr<const HeightTile> load(TerrainTileId id, std::stop_token stop) {
        const terrain_trace::Scope trace("canvas_tile_load", id);
        const auto overlay = [&](auto base, bool depths = true) {
            LakeConstraints constraints{};
            const auto surface = surface_.load();
            // Without a regional archive the vector pack still owns
            // observations, including the harbor's charted depth bands.
            const auto index = surface->depthIndex(id);
            auto active = surface->apply(std::move(base), stop, depths, &constraints, index.parent_path());
#ifdef CHART_API_HAS_FEATURE_DATABASE
            if (active && !index.empty()) {
                try {
                    return applyChartDepths(index,active,stop,nullptr,&constraints);
                } catch (const std::exception&) {
                    if (stop.stop_requested()) return std::shared_ptr<const HeightTile>{};
                    terrain_trace::instant("packed_depth_unavailable",id);
                }
            }
#endif
            return applyLakeOutlines(std::move(active),stop,&constraints);
        };
        const auto worldTile = [&]() -> std::shared_ptr<const HeightTile> {
            auto world = installedWorldTerrain(id);
            if (world && world->id != id) world = refinePackedTerrain(*world, id);
            // Rasterize the active chart on the requested lattice. A
            // world parent only knows the sign of the terrain elevation.
            return overlay(std::move(world),false);
        };
        std::filesystem::path chart;
        const auto display = [&](std::shared_ptr<const HeightTile> base,
                                 const LandSupport* support = nullptr) -> std::shared_ptr<const HeightTile> {
            if (!base || stop.stop_requested()) return {};
            if (chart.empty()) return overlay(std::move(base),false);
            const auto bounds = terrainTileBounds(id);
            const auto lo = toGeographic({bounds.west,bounds.south});
            const auto hi = toGeographic({bounds.east,bounds.north});
            if (!packIntersects(chart,lo.longitude,lo.latitude,hi.longitude,hi.latitude)) return worldTile();
            LakeConstraints constraints{};
            auto active = surface_.load()->apply(std::move(base), stop, true, &constraints, chart);
#ifdef CHART_API_HAS_FEATURE_DATABASE
            try {
                return applyChartDepths(chart/"depths.sqlite",std::move(active),stop,support,&constraints);
            } catch (const std::exception&) {
                if (stop.stop_requested()) return {};
                terrain_trace::instant("packed_depth_unavailable",id);
            }
#endif
            return worldTile();
        };
        if (auto prepared = installedDisplayTerrain(id,chart)) return display(std::move(prepared));
        if (id.zoom == 0 && world_.revision() == 0 && !packagedRoot_.load()) {
            try {
                if (auto root = world_.loadPackagedRoot(stop)) {
                    packagedRoot_.store(std::move(root));
                    if (wake_) wake_();
                }
            } catch (const std::exception&) {
                // Optional early presentation. Normal source discovery can still load the root.
            }
        }
        const auto input = inventory_.sources(id);
        if (id.zoom > 12 && id.zoom <= ChartSurface::depthZoom && input.rasters.empty()) {
            const auto shift = id.zoom - 12;
            const TerrainTileId parent{12, id.x >> shift, id.y >> shift};
            if (installedRegionalTerrain(parent)) {
                if (auto base = installedDisplayTerrain(parent,chart)) {
                    LandSupport support;
                    auto detail = refinePackedTerrain(*base,id,&support);
                    return display(std::move(detail),&support);
                }
            }
        }
        if (id.zoom > 9 && input.rasters.empty()) {
            if (auto world = worldTile()) return world;
        }
        auto base = world_.load(id, stop);
        if (!base || stop.stop_requested()) return base;
        if (input.rasters.empty()) return overlay(std::move(base));
        auto composed = regional_.load(*base, input, stop).tile;
        if (stop.stop_requested()) return {};
        if (!composed) return overlay(std::move(base));
        composed = overlay(std::move(composed));
        if (!composed) return {};

        const std::lock_guard lock(presentationMutex_);
        std::erase_if(regionalTiles_, [](const auto& entry) { return entry.second.expired(); });
        regionalTiles_.insert_or_assign(id, composed);
        return composed;
    }

    bool presented(const std::function<bool(TerrainTileId, const HeightTile*)>& test) const {
        std::vector<std::pair<TerrainTileId, std::shared_ptr<const HeightTile>>> candidates;
        {
            const std::lock_guard lock(presentationMutex_);
            candidates.reserve(regionalTiles_.size());
            for (const auto& [id, tile] : regionalTiles_) {
                if (auto current = tile.lock()) candidates.emplace_back(id, std::move(current));
            }
        }
        return std::ranges::any_of(candidates, [&](const auto& item) {
            return test(item.first, item.second.get());
        });
    }

private:
    WorldTerrainSource world_;
    RegionalTerrainInventory inventory_;
    RegionalTerrainStore regional_;
    std::function<void()> wake_;
    std::atomic<std::shared_ptr<const HeightTile>> packagedRoot_;
    std::atomic<std::shared_ptr<const ChartSurface>> surface_;
    mutable std::mutex presentationMutex_;
    std::map<TerrainTileId, std::weak_ptr<const HeightTile>> regionalTiles_;
};

} // namespace

class TerrainCanvas::Impl {
public:
    Impl(WorkerPool& preparation, TerrainCanvasOptions options)
        : preparation_(preparation), options_(std::move(options)) {
        if (std::ranges::any_of(options_.providers, [](bool enabled) { return enabled; })) {
            source_ = std::make_shared<CanvasTerrainSource>(options_);
            source_->setSurface(surface_);
            engine_ = std::make_unique<TerrainEngine>(preparation_, TerrainEngineOptions{
                .load = [source = source_](TerrainTileId id, std::stop_token stop) { return source->load(id, stop); },
                .wake = options_.wake,
                .resources = options_.resources,
                .maxZoom = maximumTerrainZoom,
                // Keep workers fed while a frame consumes the preceding completions.
                // The pending limit still bounds speculative jobs and resource use.
                .maxPending = std::min<std::size_t>(4 * preparation_.size(), 16),
                .availableWorldResolution = [source = source_] { return source->availableWorldResolution(); },
                .projectedErrorPixels = projectedErrorPixels(),
                .errorCertificates = [source = source_] { return source->errorCertificates(); },
                .certificateEligible = [source = source_](TerrainTileId id) { return source->certificateEligible(id); },
                .recordErrorCertificate = [source = source_](const auto& tile, const auto& error) {
                    source->recordErrorCertificate(tile, error);
                },
                .surfaceDetailZoom = [this](TerrainTileId id) {
                    auto parent = id;
                    while (parent.zoom > 12) parent = {parent.zoom-1,parent.x/2,parent.y/2};
                    if (parent.zoom == 12 && installedRegionalTerrain(parent)) return ChartSurface::depthZoom;
                    return surface_->detailZoom(id);
                },
                .beyondWorldTier = [this](TerrainTileId id) {
                    return id.zoom > worldLimit_ && !installedRegionalTerrain(id);
                },
            });
        }
    }

    ~Impl() {
        cancelRefresh();
        const std::lock_guard lock(*refreshWakeGate_);
    }

    void setCharts(std::span<const std::shared_ptr<const Chart>> charts) {
        if (std::ranges::equal(charts_, charts)) return;
        charts_.assign(charts.begin(), charts.end());
        if (regional_) regional_->setCharts(charts_);
        if (engine_) {
            const auto previous = std::exchange(surface_,
                std::make_shared<const ChartSurface>(charts, options_.resources, surface_.get()));
            // Cancel reads of affected tiles before publishing the new mask.
            engine_->invalidateTiles([&](TerrainTileId id) { return surface_->differs(*previous, id); });
            source_->setSurface(surface_);
        }
    }

    TerrainCanvasFrame update(View view, Point size, Activity charts, bool active, bool approaching, bool regional,
                              Point drawable) {
        const terrain_trace::Scope trace("terrain_viewport_update");
        TerrainCanvasFrame frame;
        const bool detailEnabled = source_ && regional && (active || approaching);
        // Interactive acquisition survives a flat view and a hidden relief layer.
        // Snapshot and headless jobs still request only their displayed inputs.
        const bool acquire = source_ && !options_.viewportOnly;
        if ((detailEnabled || acquire) && !regional_) {
            regional_ = std::make_unique<ReliefLoader>(preparation_, options_.cacheDirectory, options_.offline,
                options_.viewportOnly, options_.prefetchNm, options_.wake,
                ReliefRasterSource{.providers = options_.providers}, options_.resources);
            regional_->setCharts(charts_);
        }
        if (regional_ && regional_->requestViewport(view, size, charts, detailEnabled || (acquire && regional))) {
            regionalReady_ = false;
        }
        if (engine_) {
            if (regional_) {
                if (const auto inputs = regional_->takeTerrainInputs()) {
                    engine_->invalidateRegions(source_->registerSources(*inputs));
                }
            }
            if (active || approaching) {
                const auto generation = packGeneration();
                if (generation != packs_) {
                    packs_ = generation;
                    hasWorld_ = std::ranges::any_of(packRoots(), [](const auto& root) {
                        return root.parent_path().filename()=="world-3d";
                    });
                    engine_->invalidate();
                }
                if (hasWorld_) {
                    const auto pixel = drawable.x > 0 && drawable.y > 0 && size.x > 0 && size.y > 0
                        ? view.metersPerPixel * std::min(size.x/drawable.x,size.y/drawable.y) : view.metersPerPixel;
                    tier_ = basemapResolutionForScale(displayedScale(view,pixel),tier_);
                    worldLimit_ = worldTerrainZoom(*tier_);
                } else worldLimit_ = maximumTerrainZoom;
                refreshSources();
                const auto viewport = viewportBounds(view, displayedSize(view, size), terrainLodGuardPixels);
                auto domains = viewport.valid() ? source_->detailDomains(viewport) : std::vector<TerrainTileId>{};
                if (domains != detailDomains_) {
                    engine_->setDetailDomains(domains);
                    detailDomains_ = std::move(domains);
                }
            } else if (sourceRefresh_) {
                cancelRefresh();
            }
            frame.surface = engine_->frame(view, size, active || approaching, !options_.viewportOnly, drawable);
            const bool normalRoot = !frame.surface.tiles.empty() && frame.surface.tiles.front()->id.zoom == 0;
            bool usingPackagedRoot = false;
            if (normalRoot) {
                source_->releasePackagedRoot();
            } else if ((active || approaching) &&
                       (frame.surface.pending || frame.surface.resourceLimited || frame.surface.missing)) {
                if (auto fallback = source_->packagedRoot()) {
                    frame.surface.tiles.insert(frame.surface.tiles.begin(), std::move(fallback));
                    usingPackagedRoot = true;
                }
            }
            frame.surface.changed |= std::exchange(packagedRootShown_, usingPackagedRoot) != usingPackagedRoot;
        }
        frame.resourceLimited = frame.surface.resourceLimited;
        if (!regional_) {
            frame.regionalReady = true;
            return frame;
        }

        if (auto update = regional_->take(); update) {
            frame.regionalReadyChanged = update->ready && !regionalReady_;
            regionalReady_ = update->ready;
            limited_ = update->resourceLimited;
        }
        const bool drawDetail = active && regional;
        if (detailEnabled) frame.resourceLimited += limited_;
        frame.regionalReady = !drawDetail || regionalReady_;
        return frame;
    }

    bool confirmPresentation(const std::function<bool(TerrainTileId, const HeightTile*)>& test) {
        const auto source = source_;
        return source && source->presented(test);
    }

private:
    void cancelRefresh() {
        if (!refreshStop_.request_stop()) return;
        if (sourceRefresh_ && preparation_.cancelQueued(refreshJob_)) {
            sourceRefresh_.reset();
            nextRefresh_ = {};
        }
        // Keep a running refresh's future. It may already have published
        // changed source domains that must be invalidated on re-entry.
    }

    void refreshSources() {
        const auto revision = source_->worldRevision();
        if (revision != 0) {
            if (worldRevision_ != 0 && worldRevision_ != revision) engine_->invalidate();
            worldRevision_ = revision;
        }

        const auto now = std::chrono::steady_clock::now();
        if (sourceRefresh_) {
            if (sourceRefresh_->wait_for(std::chrono::seconds(0)) != std::future_status::ready) return;
            try {
                engine_->invalidateRegions(sourceRefresh_->get());
            } catch (const std::exception&) {
                // Existing source metadata remains usable after an unsuccessful refresh.
            }
            sourceRefresh_.reset();
        }
        if (now < nextRefresh_) return;

        // The previous future can become ready before its worker reaches
        // the wake gate. Retire that token before replacing its owner.
        refreshStop_.request_stop();
        refreshStop_ = std::stop_source{};
        auto work = std::make_shared<std::packaged_task<std::vector<TerrainTileId>()>>(
            [source = source_, token = refreshStop_.get_token()] { return source->refresh(token); });
        const auto queued = terrain_trace::now();
        auto job = preparation_.tryPostTracked(Priority::nearbyChart,
            [work, stop = refreshStop_.get_token(), wake = options_.wake, gate = refreshWakeGate_, queued] {
                terrain_trace::duration("source_refresh_queue_wait", queued);
                (*work)();
                const std::lock_guard lock(*gate);
                if (wake && !stop.stop_requested()) wake();
            });
        terrain_trace::duration("source_refresh_scheduler_submission", queued);
        if (!job) return;
        refreshJob_ = *job;
        sourceRefresh_ = work->get_future();
        nextRefresh_ = now + std::chrono::seconds(2);
    }

    WorkerPool& preparation_;
    TerrainCanvasOptions options_;
    std::shared_ptr<CanvasTerrainSource> source_;
    std::shared_ptr<const ChartSurface> surface_ = std::make_shared<const ChartSurface>();
    std::unique_ptr<TerrainEngine> engine_;
    std::vector<std::shared_ptr<const Chart>> charts_;
    std::unique_ptr<ReliefLoader> regional_;
    std::optional<std::future<std::vector<TerrainTileId>>> sourceRefresh_;
    std::stop_source refreshStop_;
    std::shared_ptr<std::mutex> refreshWakeGate_{std::make_shared<std::mutex>()};
    Scheduler::JobId refreshJob_{};
    std::chrono::steady_clock::time_point nextRefresh_{};
    std::vector<TerrainTileId> detailDomains_;
    std::size_t packs_{};
    bool hasWorld_{};
    std::optional<BasemapResolution> tier_;
    int worldLimit_{maximumTerrainZoom};
    std::uint64_t worldRevision_{};
    std::size_t limited_{};
    bool regionalReady_{};
    bool packagedRootShown_{};
};

TerrainCanvas::TerrainCanvas(WorkerPool& preparation, TerrainCanvasOptions options)
    : impl_(std::make_unique<Impl>(preparation, std::move(options))) {}
TerrainCanvas::~TerrainCanvas() = default;
void TerrainCanvas::setCharts(std::span<const std::shared_ptr<const Chart>> charts) {
    if (impl_) impl_->setCharts(charts);
}
TerrainCanvasFrame TerrainCanvas::update(View view, Point logicalSize, Activity charts,
                                         bool active, bool approaching, bool regional, Point drawableSize) {
    if (!impl_) return {.surface = {}, .regionalReady = true};
    return impl_->update(view, logicalSize, charts, active, approaching, regional, drawableSize);
}
bool TerrainCanvas::confirmPresentation(const std::function<bool(TerrainTileId, const HeightTile*)>& presented) {
    return impl_ && impl_->confirmPresentation(presented);
}
void TerrainCanvas::cancel() { impl_.reset(); }

std::size_t prepareWorldTerrain(WorkerPool& workers, const std::filesystem::path& cache,
                                const std::shared_ptr<ResourceManager>& resources, View view, Point logicalSize) {
    auto source = std::make_shared<WorldTerrainSource>(cache, std::filesystem::path{}, resources);
    std::mutex mutex;
    std::condition_variable completion;
    bool woke{};
    TerrainEngine engine(workers, {
        .load = [source](TerrainTileId id, std::stop_token stop) { return source->load(id, stop, true); },
        .wake = [&] {
            {
                const std::lock_guard lock(mutex);
                woke = true;
            }
            completion.notify_one();
        },
        .resources = resources,
        .maxPending = workers.size(),
        .availableWorldResolution = [source] { return source->availableResolutionMetres(); },
    });
    for (;;) {
        auto frame = engine.frame(view, logicalSize, true);
        if (!frame.pending) {
            for (const auto& tile : frame.tiles) {
                if (tile->id.zoom == 0) continue;
                const auto [zoom, x, y] = tile->id;
                const TerrainTileId parent{zoom - 1, x / 2, y / 2};
                const auto coarse = std::ranges::lower_bound(frame.tiles, parent, {}, [](const auto& candidate) {
                    return candidate->id;
                });
                if (coarse != frame.tiles.end() && (*coarse)->id == parent) {
                    if (const auto error = terrainSurfaceApproximation(*tile, **coarse)) {
                        source->recordErrorCertificate(*tile, *error);
                    }
                }
            }
            source->flushPrepared();
            return frame.tiles.size();
        }
        std::unique_lock lock(mutex);
        completion.wait_for(lock, std::chrono::milliseconds(250), [&] { return woke; });
        woke = false;
    }
}

} // namespace chart
