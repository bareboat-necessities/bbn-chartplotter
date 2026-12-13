/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "terrain/terrain_canvas.hpp"

#include "scheduler/resource_manager.hpp"
#include "terrain/regional_terrain.hpp"
#include "terrain/terrain_source.hpp"
#include "terrain/terrain_store.hpp"

#include <algorithm>
#include <condition_variable>
#include <iostream>
#include <map>
#include <mutex>

namespace chart {
namespace {

TerrainTileId terrainId(ReliefTile id) { return {id.zoom, id.x, id.y}; }

bool overlappingAnchors(TerrainTileId a, TerrainTileId b) {
    if (a.zoom > b.zoom) std::swap(a, b);
    const auto difference = b.zoom - a.zoom;
    return a.x == (b.x >> difference) && a.y == (b.y >> difference);
}

class CanvasTerrainSource {
public:
    explicit CanvasTerrainSource(const TerrainCanvasOptions& options)
        : world_(options.cacheDirectory, {}, options.resources),
          storePath_(options.cacheDirectory.empty() ? std::filesystem::path{} :
                     options.cacheDirectory / terrainStoreCacheDirectory / normalizedTerrainDatabaseName) {}

    std::vector<TerrainTileId> update(const RegionalReliefCoverage& coverage) {
        const std::lock_guard lock(mutex_);
        const auto stamp = ++sequence_;
        std::vector<TerrainTileId> changed;
        for (const auto& input : coverage) {
            const auto id = terrainId(input.tile);
            if (!validTerrainTileId(id) || id.zoom == 0) continue;
            const auto* raster = regionalTerrainRaster(input);
            if (!raster) {
                std::erase_if(entries_, [&](const auto& entry) {
                    if (entry.first != id && (!input.charted || !overlappingAnchors(entry.first, id))) return false;
                    changed.push_back(entry.first);
                    return true;
                });
                continue;
            }
            std::erase_if(entries_, [&](const auto& entry) {
                if (entry.first == id || !overlappingAnchors(entry.first, id)) return false;
                changed.push_back(entry.first);
                return true;
            });
            auto [item, inserted] = entries_.try_emplace(id);
            auto& entry = item->second;
            entry.lastSeen = stamp;
            if (inserted || *raster != entry.raster) {
                entry.input = input;
                entry.raster = *raster;
                entry.payload.reset();
                entry.admitted = false;
                entry.failed = false;
                entry.revision = stamp;
                changed.push_back(id);
            }
        }
        while (entries_.size() > maximumRegionalSources) {
            const auto oldest = std::ranges::min_element(entries_, {}, [](const auto& entry) {
                return entry.second.lastSeen;
            });
            changed.push_back(oldest->first);
            entries_.erase(oldest);
        }
        return changed;
    }

    std::vector<TerrainTileId> anchors() const {
        const std::lock_guard lock(mutex_);
        std::vector<TerrainTileId> ids;
        ids.reserve(entries_.size());
        for (const auto& [id, entry] : entries_) ids.push_back(id);
        return ids;
    }

    std::shared_ptr<const HeightTile> load(TerrainTileId id, std::stop_token stop) {
        auto candidate = snapshot(id);
        auto base = world_.load(id, stop);
        if (!candidate || stop.stop_requested()) return base;

        std::shared_ptr<const HeightTile> tile;
        try {
            if (base) tile = loadRegional(*base, candidate->input, stop);
        } catch (const ResourcePressure&) {
            throw;
        } catch (const std::exception& error) {
            std::clog << "Regional terrain normalization: " << error.what() << '\n';
        }
        if (stop.stop_requested()) return {};
        const std::lock_guard lock(mutex_);
        const auto current = entries_.find(id);
        if (current == entries_.end() || current->second.revision != candidate->revision) return {};
        if (tile) {
            current->second.payload = tile;
            current->second.failed = false;
            return tile;
        }
        current->second.failed = true;
        failed_ = true;
        return base;
    }

    RegionalTerrainState rasterOnlyState(ReliefTile tile, std::span<const ReliefRaster> rasters) const {
        const auto id = terrainId(tile);
        if (!validTerrainTileId(id) || id.zoom == 0 || rasters.size() != 1 || !eligibleRegionalEtopoRaster(rasters.front())) {
            return RegionalTerrainState::unsupported;
        }
        const std::lock_guard lock(mutex_);
        const auto it = entries_.find(id);
        if (it == entries_.end() || rasters.front() != it->second.raster) return RegionalTerrainState::pending;
        if (it->second.failed) return RegionalTerrainState::unsupported;
        return it->second.admitted && !it->second.payload.expired()
            ? RegionalTerrainState::presented : RegionalTerrainState::pending;
    }

    bool takeFailure() {
        const std::lock_guard lock(mutex_);
        return std::exchange(failed_, false);
    }

    std::pair<bool, bool> presented(const std::function<bool(TerrainTileId, const HeightTile*)>& test) {
        bool visible{};
        bool changed{};
        const std::lock_guard lock(mutex_);
        for (auto& [id, entry] : entries_) {
            const auto current = entry.payload.lock();
            if (!current || !test(id, current.get())) continue;
            visible = true;
            changed |= !std::exchange(entry.admitted, true);
        }
        return {visible, changed};
    }

private:
    struct Entry {
        RegionalReliefInputs input;
        ReliefRaster raster;
        std::weak_ptr<const HeightTile> payload;
        std::uint64_t revision{};
        std::uint64_t lastSeen{};
        bool admitted{};
        bool failed{};
    };
    struct Candidate {
        RegionalReliefInputs input;
        std::uint64_t revision{};
    };
    static constexpr std::size_t maximumRegionalSources = 96;

    std::optional<Candidate> snapshot(TerrainTileId id) const {
        const std::lock_guard lock(mutex_);
        if (const auto found = entries_.find(id); found != entries_.end()) {
            return Candidate{found->second.input, found->second.revision};
        }
        return {};
    }

    std::shared_ptr<const HeightTile> loadRegional(const HeightTile& base, const RegionalReliefInputs& inputs,
                                                    std::stop_token stop) {
        const auto key = regionalTerrainGeneration(base, inputs);
        if (!key) return {};
        if (!storeAttempted_ && !storePath_.empty()) {
            storeAttempted_ = true;
            try {
                store_ = std::make_unique<TerrainStore>(storePath_);
            } catch (const std::exception& error) {
                std::clog << "Regional terrain store: " << error.what() << '\n';
            }
        }
        try {
            if (store_) {
                if (auto cached = store_->read(base.id, *key)) return std::make_shared<HeightTile>(std::move(*cached));
            }
        } catch (const std::exception& error) {
            std::clog << "Regional terrain cache: " << error.what() << '\n';
            store_.reset();
        }
        auto tile = composeRegionalTerrain(base, inputs, stop);
        if (!tile || stop.stop_requested()) return {};
        try {
            if (store_) (void)store_->write(*key, *tile);
        } catch (const std::exception& error) {
            std::clog << "Regional terrain cache: " << error.what() << '\n';
            store_.reset();
        }
        return tile;
    }

    WorldTerrainSource world_;
    std::filesystem::path storePath_;
    // The engine admits one source load at a time. No canvas code uses the store.
    std::unique_ptr<TerrainStore> store_;
    bool storeAttempted_{};
    mutable std::mutex mutex_;
    std::map<TerrainTileId, Entry> entries_;
    std::uint64_t sequence_{};
    bool failed_{};
};

} // namespace

class TerrainCanvas::Impl {
public:
    Impl(WorkerPool& preparation, TerrainCanvasOptions options)
        : preparation_(preparation), options_(std::move(options)) {
        if (options_.providers[static_cast<std::size_t>(ReliefProvider::gebco)]) {
            source_ = std::make_shared<CanvasTerrainSource>(options_);
            engine_ = std::make_unique<TerrainEngine>(preparation_, TerrainEngineOptions{
                .load = [source = source_](TerrainTileId id, std::stop_token stop) { return source->load(id, stop); },
                .wake = options_.wake,
                .resources = options_.resources,
                .maxZoom = maximumTerrainZoom,
                .maxPending = 1,
            });
        }
    }

    void addChart(const Chart& chart) { enc_.add(chart); }

    TerrainCanvasFrame update(View view, Point size, Activity charts, bool active, bool approaching, bool regional) {
        TerrainCanvasFrame frame;
        const bool detailEnabled = regional && (active || approaching);
        if (detailEnabled && !regional_) {
            ReliefRasterSource rasters{.providers = options_.providers, .publishTerrainInputs = bool(source_)};
            if (source_) {
                rasters.useTerrainHeightfield = [source = source_](ReliefTile tile, std::span<const ReliefRaster> files) {
                    return source->rasterOnlyState(tile, files);
                };
            }
            regional_ = std::make_unique<ReliefLoader>(preparation_, options_.cacheDirectory, options_.offline,
                options_.viewportOnly, options_.prefetchNm, options_.wake, options_.datums, std::move(rasters),
                options_.resources);
        }
        if (source_ && regional_ && source_->takeFailure()) regional_->terrainPresentationChanged();
        if (regional_ && regional_->requestViewport(view, size, charts, detailEnabled, enc_)) regionalReady_ = false;
        if (source_ && regional_) {
            if (const auto inputs = regional_->takeTerrainInputs()) {
                const auto changed = source_->update(*inputs);
                if (!changed.empty()) {
                    const auto anchors = source_->anchors();
                    engine_->setDetailAnchors(anchors);
                    engine_->invalidateTiles(changed);
                    regional_->terrainPresentationChanged();
                }
            }
        }
        if (engine_) frame.surface = engine_->frame(view, size, active || approaching, !options_.viewportOnly);
        frame.resourceLimited = frame.surface.resourceLimited;
        if (!regional_) {
            frame.regionalReady = true;
            return frame;
        }

        if (auto update = regional_->take(); update && detailEnabled) {
            frame.regionalReadyChanged = update->ready && !regionalReady_;
            regionalReady_ = update->ready;
            limited_ = update->resourceLimited;
            datum_ = std::move(update->datum);
            std::vector<std::shared_ptr<const ReliefMesh>> meshes;
            meshes.reserve(update->meshes.size());
            for (auto& [id, mesh] : update->meshes) meshes.push_back(std::move(mesh));
            if (meshes != meshes_) {
                meshes_ = std::move(meshes);
                dirtyRegional_ = true;
            }
            std::vector<Bounds> protectedAreas;
            protectedAreas.reserve(update->unmeshedDatumTiles.size());
            for (const auto tile : update->unmeshedDatumTiles) protectedAreas.push_back(reliefTileBounds(tile));
            if (protectedAreas != protected_) {
                protected_ = std::move(protectedAreas);
                dirtyRegional_ = true;
            }
        }
        const bool drawDetail = active && regional;
        if (dirtyRegional_ && drawDetail) {
            frame.constrained = meshes_;
            frame.protectedNauticalAreas = protected_;
            dirtyRegional_ = false;
        }
        if (detailEnabled) frame.resourceLimited += limited_;
        frame.regionalAvailable = drawDetail && !meshes_.empty();
        frame.regionalReady = !drawDetail || regionalReady_;
        if (drawDetail) frame.datum = datum_;
        return frame;
    }

    bool confirmPresentation(const std::function<bool(TerrainTileId, const HeightTile*)>& test) {
        if (!source_ || !regional_) return false;
        const auto [visible, changed] = source_->presented(test);
        if (changed) regional_->terrainPresentationChanged();
        return visible;
    }

    void cancel() {
        if (regional_) regional_->cancel();
        engine_.reset();
    }

private:
    WorkerPool& preparation_;
    TerrainCanvasOptions options_;
    std::shared_ptr<CanvasTerrainSource> source_;
    std::unique_ptr<TerrainEngine> engine_;
    EncReliefSources enc_;
    std::unique_ptr<ReliefLoader> regional_;
    ReliefDatumSummary datum_;
    std::vector<std::shared_ptr<const ReliefMesh>> meshes_;
    std::vector<Bounds> protected_;
    std::size_t limited_{};
    bool regionalReady_{};
    bool dirtyRegional_{};
};

TerrainCanvas::TerrainCanvas(WorkerPool& preparation, TerrainCanvasOptions options)
    : impl_(std::make_unique<Impl>(preparation, std::move(options))) {}
TerrainCanvas::~TerrainCanvas() = default;
void TerrainCanvas::addChart(const Chart& chart) { impl_->addChart(chart); }
TerrainCanvasFrame TerrainCanvas::update(View view, Point logicalSize, Activity charts,
                                         bool active, bool approaching, bool regional) {
    return impl_->update(view, logicalSize, charts, active, approaching, regional);
}
bool TerrainCanvas::confirmPresentation(const std::function<bool(TerrainTileId, const HeightTile*)>& presented) {
    return impl_->confirmPresentation(presented);
}
void TerrainCanvas::cancel() { impl_->cancel(); }

std::size_t prepareWorldTerrain(WorkerPool& workers, const std::filesystem::path& cache,
                                const std::shared_ptr<ResourceManager>& resources, View view, Point logicalSize) {
    auto source = std::make_shared<WorldTerrainSource>(cache, std::filesystem::path{}, resources);
    std::mutex mutex;
    std::condition_variable completion;
    bool woke{};
    TerrainEngine engine(workers, {
        .load = [source](TerrainTileId id, std::stop_token stop) { return source->load(id, stop); },
        .wake = [&] {
            {
                const std::lock_guard lock(mutex);
                woke = true;
            }
            completion.notify_one();
        },
        .resources = resources,
        .maxPending = 1,
    });
    for (;;) {
        auto frame = engine.frame(view, logicalSize, true);
        if (!frame.pending) return frame.tiles.size();
        std::unique_lock lock(mutex);
        completion.wait_for(lock, std::chrono::milliseconds(250), [&] { return woke; });
        woke = false;
    }
}

} // namespace chart
