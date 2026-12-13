/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "terrain/terrain_canvas.hpp"

#include "scheduler/resource_manager.hpp"
#include "terrain/regional_terrain.hpp"
#include "terrain/regional_terrain_store.hpp"
#include "terrain/terrain_source.hpp"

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

bool sameElevationSource(const ReliefRaster& a, const ReliefRaster& b) {
    // The visual heightfield uses a single eligible raster. GEBCO's optional
    // type identifiers inform survey overlays but leave this surface unchanged.
    return a.path.native() == b.path.native() && a.identity == b.identity &&
           a.datum == b.datum && a.source == b.source;
}

class CanvasTerrainSource {
public:
    explicit CanvasTerrainSource(const TerrainCanvasOptions& options)
        : world_(options.cacheDirectory, {}, options.resources),
          regional_(options.cacheDirectory, options.resources) {}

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
            const auto* previous = inserted ? nullptr : regionalTerrainRaster(entry.input);
            if (!previous || !sameElevationSource(*raster, *previous)) {
                entry.input = input;
                entry.payload.reset();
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
        for (const auto& [id, entry] : entries_) {
            if (!entry.failed) ids.push_back(id);
        }
        return ids;
    }

    std::shared_ptr<const HeightTile> load(TerrainTileId id, std::stop_token stop) {
        auto candidate = snapshot(id);
        auto base = world_.load(id, stop);
        if (!candidate || stop.stop_requested()) return base;

        std::shared_ptr<const HeightTile> tile;
        try {
            if (base) tile = regional_.load(*base, candidate->input, stop).tile;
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

    bool takeFailure() {
        const std::lock_guard lock(mutex_);
        return std::exchange(failed_, false);
    }

    bool presented(const std::function<bool(TerrainTileId, const HeightTile*)>& test) const {
        const std::lock_guard lock(mutex_);
        return std::ranges::any_of(entries_, [&](const auto& item) {
            const auto current = item.second.payload.lock();
            return current && test(item.first, current.get());
        });
    }

private:
    struct Entry {
        RegionalReliefInputs input;
        std::weak_ptr<const HeightTile> payload;
        std::uint64_t revision{};
        std::uint64_t lastSeen{};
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

    WorldTerrainSource world_;
    RegionalTerrainStore regional_;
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
        if (std::ranges::any_of(options_.providers, [](bool enabled) { return enabled; })) {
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

    void setCharts(std::span<const Chart* const> charts) { enc_.assign(charts); }

    TerrainCanvasFrame update(View view, Point size, Activity charts, bool active, bool approaching, bool regional) {
        TerrainCanvasFrame frame;
        const bool detailEnabled = source_ && regional && (active || approaching);
        if (detailEnabled && !regional_) {
            regional_ = std::make_unique<ReliefLoader>(preparation_, options_.cacheDirectory, options_.offline,
                options_.viewportOnly, options_.prefetchNm, options_.wake,
                ReliefRasterSource{.providers = options_.providers}, options_.resources);
        }
        if (regional_ && regional_->requestViewport(view, size, charts, detailEnabled, enc_)) regionalReady_ = false;
        if (regional_) {
            const auto inputs = regional_->takeTerrainInputs();
            const auto changed = inputs ? source_->update(*inputs) : std::vector<TerrainTileId>{};
            const bool failed = source_->takeFailure();
            if (!changed.empty() || failed) engine_->setDetailAnchors(source_->anchors());
            if (!changed.empty()) engine_->invalidateTiles(changed);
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
        }
        const bool drawDetail = active && regional;
        if (detailEnabled) frame.resourceLimited += limited_;
        frame.regionalReady = !drawDetail || regionalReady_;
        return frame;
    }

    bool confirmPresentation(const std::function<bool(TerrainTileId, const HeightTile*)>& test) {
        return source_ && source_->presented(test);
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
    std::size_t limited_{};
    bool regionalReady_{};
};

TerrainCanvas::TerrainCanvas(WorkerPool& preparation, TerrainCanvasOptions options)
    : impl_(std::make_unique<Impl>(preparation, std::move(options))) {}
TerrainCanvas::~TerrainCanvas() = default;
void TerrainCanvas::setCharts(std::span<const Chart* const> charts) { impl_->setCharts(charts); }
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
