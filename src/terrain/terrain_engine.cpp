/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "terrain/terrain_engine.hpp"

#include "core/navigation.hpp"
#include "scheduler/resource_manager.hpp"
#include "scheduler/worker_pool.hpp"
#include "terrain/terrain_lod.hpp"
#include "terrain/terrain_trace.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <condition_variable>
#include <map>
#include <mutex>
#include <queue>
#include <set>
#include <stdexcept>
#include <utility>

namespace chart {
namespace {

using Clock = std::chrono::steady_clock;

constexpr TerrainTileId rootTile{};

constexpr Priority tilePriority(TerrainTileId id, bool active) {
    if (!active) return Priority::nearbyChart;
    return id == rootTile ? Priority::coarseTerrain : Priority::visibleRelief;
}

TerrainTileId child(TerrainTileId id, int quadrant) {
    return {id.zoom + 1, id.x * 2 + quadrant % 2, id.y * 2 + quadrant / 2};
}

TerrainTileId parent(TerrainTileId id) {
    return {id.zoom - 1, id.x / 2, id.y / 2};
}

bool tileContains(TerrainTileId area, TerrainTileId tile) {
    const auto depth = tile.zoom - area.zoom;
    return depth >= 0 && (tile.x >> depth) == area.x && (tile.y >> depth) == area.y;
}

bool intersectsView(Bounds bounds, Bounds footprint) {
    if (bounds.south > footprint.north || bounds.north < footprint.south) return false;
    const double westInView = bounds.west +
        std::round((footprint.center().x - bounds.center().x) / worldWidth) * worldWidth;
    return westInView <= footprint.east && westInView + bounds.east - bounds.west >= footprint.west;
}

// Provide one level of relief support around sparse survey coverage. The
// recursively added parents preserve a 2:1 boundary without substituting
// invented observations for the source raster.
void addTransitionPath(std::set<TerrainTileId>& path, TerrainTileId id, Bounds footprint) {
    if (id.zoom == 0 || !intersectsView(terrainTileBounds(id), footprint) || !path.insert(id).second) return;
    addTransitionPath(path, parent(id), footprint);
    const int count = 1 << id.zoom;
    constexpr std::array offsets{std::array{0, -1}, std::array{1, 0}, std::array{0, 1}, std::array{-1, 0}};
    for (const auto [dx, dy] : offsets) {
        const int row = id.y + dy;
        if (row < 0 || row >= count) continue;
        const int column = (id.x + dx + count) % count;
        addTransitionPath(path, parent({id.zoom, column, row}), footprint);
    }
}

bool validScreen(Point screen) {
    return std::isfinite(screen.x) && std::isfinite(screen.y) && screen.x > 0 && screen.y > 0;
}

bool validView(View view, Point screen) {
    return std::isfinite(view.center.x) && std::isfinite(view.center.y) &&
        std::isfinite(view.rotation) && std::isfinite(view.tilt) && std::abs(view.tilt) <= maximumViewTilt &&
        std::isfinite(view.metersPerPixel) && view.metersPerPixel > 0 && validScreen(screen);
}

struct Candidate {
    TerrainTileId id;
    double urgency{};
};

struct EarlierCoverage {
    bool operator()(const Candidate& a, const Candidate& b) const {
        if (a.urgency == b.urgency) return a.id > b.id;
        return a.urgency < b.urgency;
    }
};

struct Resident {
    std::shared_ptr<const HeightTile> tile;
    std::uint64_t generation{};
    std::uint64_t lastUse{};
    bool mixedSurface{};
};

bool mixedSurface(const HeightTile& tile) {
    bool land{}, water{};
    for (const auto material : tile.classification) {
        if (material == TerrainSurface::drying) return true;
        land |= material == TerrainSurface::land;
        water |= material == TerrainSurface::water;
        if (land && water) return true;
    }
    return false;
}

struct ChargedTile {
    std::shared_ptr<const HeightTile> tile;
    std::optional<ResourceReservation> reservation;
};

enum class LoadStatus { loaded, missing, failed, limited, cancelled };

struct Completion {
    TerrainTileId id;
    std::uint64_t generation{};
    LoadStatus status{};
    std::shared_ptr<const HeightTile> tile;
};

struct SharedWork {
    std::mutex mutex;
    std::condition_variable idle;
    std::size_t inFlight{};
    std::vector<Completion> completed;
};

struct ActiveJob {
    explicit ActiveJob(std::shared_ptr<SharedWork> state) : work(std::move(state)) {
        const std::lock_guard lock(work->mutex);
        ++work->inFlight;
    }

    ~ActiveJob() {
        const std::lock_guard lock(work->mutex);
        --work->inFlight;
        work->idle.notify_all();
    }

    std::shared_ptr<SharedWork> work;
};

struct Job {
    Scheduler::JobId id{};
    std::stop_source stop;
};

struct Retry {
    Clock::time_point after;
    LoadStatus status;
    unsigned failures{};
};

} // namespace

class TerrainEngine::Impl {
public:
    Impl(WorkerPool& workers, TerrainEngineOptions options)
        : workers_(workers), options_(std::move(options)) {
        if (!options_.load) throw std::invalid_argument("Terrain engine requires a source");
        options_.maxZoom = std::min(options_.maxZoom, static_cast<unsigned>(maximumTerrainZoom));
        options_.maxVisibleTiles = std::clamp<std::size_t>(options_.maxVisibleTiles, 1, 1024);
        options_.maxResidentTiles = std::clamp<std::size_t>(options_.maxResidentTiles, options_.maxVisibleTiles, 4096);
        options_.maxPending = std::clamp<std::size_t>(options_.maxPending, 1, options_.maxVisibleTiles);
        options_.retryDelay = std::clamp(options_.retryDelay, std::chrono::milliseconds(10),
            std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::minutes(30)));
        work_->completed.reserve(options_.maxPending);
        collected_.reserve(options_.maxPending);
    }

    ~Impl() {
        for (auto& [id, job] : jobs_) cancel(job);
        std::unique_lock lock(work_->mutex);
        work_->idle.wait(lock, [&] { return work_->inFlight == 0; });
    }

    TerrainFrame frame(View view, Point screen, bool enabled, bool warmFallback, Point drawable) {
        ++sequence_;
        collect();
        TerrainFrame result;
        std::set<TerrainTileId> required;
        std::set<TerrainTileId> branches;
        std::vector<Candidate> requests;
        const bool valid = validView(view, screen);
        const bool active = enabled && valid;
        if (valid && (active || warmFallback)) {
            select(view, screen, visibleBudget(screen, drawable), active, result, required, branches, requests);
        }
        updateJobs(required, active, view, screen);
        bool schedulerFull = false;
        for (const auto& request : requests) {
            if (jobs_.contains(request.id)) continue;
            if (!schedulerFull && jobs_.size() < options_.maxPending && requestTile(request.id, active)) continue;
            ++result.pending;
            schedulerFull = true;
        }
        branches_ = std::move(branches);
        prune(required, view);
        std::ranges::sort(result.tiles, {}, [](const auto& tile) { return tile->id; });
        result.pending += jobs_.size();
        result.changed = result.tiles != lastFrame_;
        lastFrame_ = result.tiles;
        return result;
    }

    void invalidate() {
        generation_ = ++generationSequence_;
        tileGenerations_.clear();
        retries_.clear();
        for (auto job = jobs_.begin(); job != jobs_.end();) {
            if (cancel(job->second)) job = jobs_.erase(job);
            else ++job;
        }
    }

    void invalidateRegions(std::span<const TerrainTileId> domains) {
        if (domains.empty()) return;
        const auto affected = [&](TerrainTileId id) {
            if (id == rootTile) return false;
            return std::ranges::any_of(domains, [id](const auto domain) {
                return validTerrainTileId(domain) && (tileContains(id, domain) || tileContains(domain, id));
            });
        };
        const auto generation = ++generationSequence_;
        for (const auto& [id, tile] : resident_) {
            if (affected(id)) tileGenerations_.insert_or_assign(id, generation);
        }
        std::erase_if(retries_, [&](const auto& entry) { return affected(entry.first); });
        for (auto job = jobs_.begin(); job != jobs_.end();) {
            if (affected(job->first)) {
                tileGenerations_.insert_or_assign(job->first, generation);
                if (cancel(job->second)) {
                    job = jobs_.erase(job);
                    continue;
                }
            }
            ++job;
        }
    }

    void setDetailDomains(std::span<const TerrainTileId> tiles) {
        detailDomains_.clear();
        detailPaths_.clear();
        for (auto id : tiles) {
            if (!validTerrainTileId(id)) continue;
            while (static_cast<unsigned>(id.zoom) > options_.maxZoom) id = parent(id);
            detailDomains_.insert(id);
            for (; id.zoom > 0; id = parent(id)) detailPaths_.insert(id);
        }
    }

private:
    [[nodiscard]] std::uint64_t generation(TerrainTileId id) const {
        const auto found = tileGenerations_.find(id);
        return found != tileGenerations_.end() ? found->second : generation_;
    }

    std::size_t visibleBudget(Point logical, Point drawable) const {
        const auto pixels = validScreen(drawable) ? drawable.x * drawable.y : logical.x * logical.y;
        const auto displayCapacity = std::min(static_cast<double>(options_.maxVisibleTiles), 64.0 + pixels / 30'000.0);
        auto limit = static_cast<std::size_t>(displayCapacity);
        if (!options_.resources) return limit;

        const auto resources = options_.resources->snapshot();
        const auto kind = static_cast<std::size_t>(ResourceKind::relief);
        const auto cpuBudget = resources.budget.cpuBytes - std::min(resources.budget.cpuBytes, resources.budget.temporaryBytes);
        const auto otherCpu = resources.cpuBytes - resources.temporaryBytes - resources.bytes[kind];
        const auto terrainCpu = cpuBudget - std::min(cpuBudget, otherCpu);
        limit = std::min(limit, terrainCpu / (sizeof(HeightTile) * 2));
        if (resources.pressured()) limit = std::min(limit, static_cast<std::size_t>(displayCapacity) / 2);
        return std::max<std::size_t>(1, limit);
    }

    void select(View view, Point screen, std::size_t budget, bool refine, TerrainFrame& result,
                std::set<TerrainTileId>& required,
                std::set<TerrainTileId>& branches, std::vector<Candidate>& requests) {
        const terrain_trace::Scope selection("required_tile_selection");
        // A guard band keeps adjacent grids available for edge balancing and
        // short pans. The tile limit also bounds this offscreen preparation.
        const auto footprint = viewportBounds(view, displayedSize(view, screen), terrainLodGuardPixels);
        const auto camera = terrainLodCamera(view);
        const auto availableSpacing = options_.availableWorldResolution ? options_.availableWorldResolution() : -1.0;
        std::set<TerrainTileId> transitionPaths;
        if (refine) {
            for (const auto id : detailDomains_) {
                if (terrainLodDistance(camera, terrainTileBounds(id)) <= terrainLodEnd(id.zoom) * terrainLodRetainScale) {
                    addTransitionPath(transitionPaths, id, footprint);
                }
            }
        }
        std::priority_queue<Candidate, std::vector<Candidate>, EarlierCoverage> candidates;
        candidates.push({rootTile, 0});
        const auto now = Clock::now();
        while (!candidates.empty() && required.size() < budget) {
            const auto next = candidates.top();
            candidates.pop();
            required.insert(next.id);
            const auto found = resident_.find(next.id);
            if (found == resident_.end() || found->second.generation != generation(next.id)) {
                const auto retry = retries_.find(next.id);
                if (retry == retries_.end() || retry->second.after <= now) requests.push_back(next);
                else if (retry->second.status == LoadStatus::limited) ++result.resourceLimited;
                else ++result.missing;
            }
            bool capped = true;
            if (found != resident_.end()) {
                auto& live = found->second;
                live.lastUse = sequence_;
                result.tiles.push_back(live.tile);

                const auto bounds = terrainTileBounds(next.id);
                const auto spacing = (bounds.east - bounds.west) / HeightTile::intervals;
                auto nativeSpacing = static_cast<double>(live.tile->provenance.resolutionMetres);
                if (std::isfinite(availableSpacing) && availableSpacing > 0) {
                    nativeSpacing = nativeSpacing > 0 ? std::min(nativeSpacing, availableSpacing) : availableSpacing;
                }
                const auto roughness = std::max(0.0, static_cast<double>(live.tile->maximumError));
                // Smooth open water needs fewer samples than a strong slope or a shoreline.
                const bool rough = live.mixedSurface || roughness >= std::max(1.0, nativeSpacing * 0.03);
                const bool flat = !live.mixedSurface && roughness <= std::max(1.0, nativeSpacing * 0.005);
                const auto usefulSpacing = rough ? nativeSpacing * 0.5 : flat ? nativeSpacing * 2.0 : nativeSpacing;
                capped = nativeSpacing > 0 && spacing <= usefulSpacing;
            }
            if (!refine || static_cast<unsigned>(next.id.zoom) >= options_.maxZoom) continue;

            for (int quadrant = 0; quadrant < 4; ++quadrant) {
                const auto id = child(next.id, quadrant);
                // Known sources can normalize independently of their ancestors.
                if (capped && !detailPaths_.contains(id) && !transitionPaths.contains(id)) continue;
                const auto childBounds = terrainTileBounds(id);
                if (!intersectsView(childBounds, footprint)) continue;
                const auto distance = terrainLodDistance(camera, childBounds);
                const auto range = terrainLodEnd(id.zoom);
                const auto threshold = range * (branches_.contains(id) ? terrainLodRetainScale : 1.0);
                if (distance > threshold) continue;
                branches.insert(id);
                // Coarser coverage wins over a dense chain near the center.
                candidates.push({id, std::ldexp(1.0 / (1.0 + distance / range), -id.zoom)});
            }
        }
    }

    bool requestTile(TerrainTileId id, bool active) {
        const terrain_trace::Scope submission("scheduler_submission", id);
        const auto entry = jobs_.try_emplace(id).first;
        const auto token = entry->second.stop.get_token();
        auto run = [id, stamp = generation(id), token, queued = terrain_trace::now(), load = options_.load, wake = options_.wake,
                    resources = options_.resources, active = std::make_shared<ActiveJob>(work_)] {
            terrain_trace::duration("worker_queue_wait", queued, id);
            const terrain_trace::Scope worker("tile_worker", id);
            Completion result{id, stamp, LoadStatus::missing, {}};
            try {
                std::optional<ResourceReservation> reservation;
                if (resources && !token.stop_requested()) {
                    reservation = resources->tryReserve(ResourceKind::relief, sizeof(ChargedTile) + sizeof(HeightTile));
                    if (!reservation) result.status = LoadStatus::limited;
                }
                if (result.status != LoadStatus::limited && !token.stop_requested()) {
                    if (auto tile = load(id, token); tile && tile->id == id) {
                        if (reservation) {
                            auto dynamicBytes = tile->sampleSources.capacity() +
                                tile->contributions.capacity() * sizeof(TerrainSourceContribution) +
                                tile->provenance.source.capacity() + tile->provenance.version.capacity() +
                                tile->provenance.datum.capacity();
                            for (const auto& source : tile->contributions) {
                                dynamicBytes += source.source.capacity() + source.generation.capacity() + source.datum.capacity();
                            }
                            if (!reservation->tryGrow(dynamicBytes)) throw ResourcePressure("Terrain provenance");
                            const auto* address = tile.get();
                            auto owned = std::make_shared<ChargedTile>(ChargedTile{std::move(tile), std::move(reservation)});
                            result.tile = std::shared_ptr<const HeightTile>(std::move(owned), address);
                        } else {
                            result.tile = std::move(tile);
                        }
                        result.status = LoadStatus::loaded;
                    }
                }
            } catch (const ResourcePressure&) {
                result.status = LoadStatus::limited;
            } catch (...) {
                result.status = LoadStatus::failed;
            }
            if (token.stop_requested()) {
                result.tile.reset();
                result.status = LoadStatus::cancelled;
            }
            {
                const terrain_trace::Scope publication("cpu_tile_publication", id);
                const std::lock_guard lock(active->work->mutex);
                active->work->completed.push_back(std::move(result));
            }
            if (wake) {
                try { wake(); } catch (...) {}
            }
        };
        const auto job = workers_.tryPostTracked(tilePriority(id, active), std::move(run));
        if (!job) {
            jobs_.erase(entry);
            return false;
        }
        entry->second.id = *job;
        return true;
    }

    void collect() {
        {
            const std::lock_guard lock(work_->mutex);
            if (work_->completed.empty()) return;
            collected_.swap(work_->completed);
        }
        const auto now = Clock::now();
        for (auto& entry : collected_) {
            jobs_.erase(entry.id);
            if (entry.generation != generation(entry.id) || entry.status == LoadStatus::cancelled) continue;
            if (entry.tile) {
                const bool mixed = mixedSurface(*entry.tile);
                resident_.insert_or_assign(entry.id, Resident{std::move(entry.tile), entry.generation, sequence_, mixed});
                terrain_trace::instant("cpu_tile_resident", entry.id, static_cast<std::int64_t>(sequence_));
                retries_.erase(entry.id);
            } else {
                const auto previous = retries_.find(entry.id);
                const auto failures = previous == retries_.end() || previous->second.status != entry.status ? 0U :
                    std::min(5U, previous->second.failures + 1);
                auto delay = options_.retryDelay;
                if (entry.status == LoadStatus::failed) delay = std::min(delay, std::chrono::milliseconds(1000));
                if (entry.status == LoadStatus::limited) delay = std::min(delay, std::chrono::milliseconds(250));
                else delay = std::min(delay * (1 << failures),
                                      std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::minutes(30)));
                retries_.insert_or_assign(entry.id, Retry{now + delay, entry.status, failures});
            }
        }
        collected_.clear();
    }

    bool cancel(Job& job) {
        job.stop.request_stop();
        return workers_.cancelQueued(job.id);
    }

    void updateJobs(const std::set<TerrainTileId>& required, bool active, View view, Point screen) {
        for (auto job = jobs_.begin(); job != jobs_.end();) {
            auto& [id, pending] = *job;
            if (required.contains(id)) {
                workers_.prioritize(pending.id, tilePriority(id, active));
            } else if (!active || screenDistance(view, terrainTileBounds(id)) > std::max(screen.x, screen.y) * 2.0) {
                if (cancel(pending)) {
                    job = jobs_.erase(job);
                    continue;
                }
            } else {
                workers_.prioritize(pending.id, Priority::nearbyChart);
            }
            ++job;
        }
    }

    void prune(const std::set<TerrainTileId>& required, View view) {
        const bool pressure = options_.resources && options_.resources->snapshot().pressured();
        const auto limit = pressure ? std::min(options_.maxResidentTiles, required.size() + 8) : options_.maxResidentTiles;
        std::size_t evicted{};
        while (resident_.size() > limit) {
            auto victim = resident_.end();
            for (auto entry = resident_.begin(); entry != resident_.end(); ++entry) {
                if (entry->first == rootTile || required.contains(entry->first)) continue;
                if (victim == resident_.end() || entry->second.lastUse < victim->second.lastUse ||
                    (entry->second.lastUse == victim->second.lastUse &&
                     screenDistance(view, terrainTileBounds(entry->first)) > screenDistance(view, terrainTileBounds(victim->first)))) {
                    victim = entry;
                }
            }
            if (victim == resident_.end()) break;
            resident_.erase(victim);
            ++evicted;
        }
        if (options_.resources && evicted) options_.resources->recordEvictions(evicted);
        const auto retryLimit = options_.maxResidentTiles * 2;
        while (retries_.size() > retryLimit) {
            const auto earliest = std::ranges::min_element(retries_, {}, [](const auto& entry) { return entry.second.after; });
            retries_.erase(earliest);
        }
        std::erase_if(tileGenerations_, [&](const auto& entry) {
            return !resident_.contains(entry.first) && !jobs_.contains(entry.first);
        });
    }

    WorkerPool& workers_;
    TerrainEngineOptions options_;
    std::shared_ptr<SharedWork> work_{std::make_shared<SharedWork>()};
    std::vector<Completion> collected_;
    std::map<TerrainTileId, Job> jobs_;
    std::map<TerrainTileId, Resident> resident_;
    std::map<TerrainTileId, Retry> retries_;
    std::map<TerrainTileId, std::uint64_t> tileGenerations_;
    std::set<TerrainTileId> detailDomains_;
    std::set<TerrainTileId> detailPaths_;
    std::set<TerrainTileId> branches_;
    std::vector<std::shared_ptr<const HeightTile>> lastFrame_;
    std::uint64_t generation_{1};
    std::uint64_t generationSequence_{1};
    std::uint64_t sequence_{};
};

TerrainEngine::TerrainEngine(WorkerPool& workers, TerrainEngineOptions options)
    : impl_(std::make_unique<Impl>(workers, std::move(options))) {}

TerrainEngine::~TerrainEngine() = default;

TerrainFrame TerrainEngine::frame(View view, Point logicalSize, bool enabled, bool warmFallback, Point drawableSize) {
    return impl_->frame(view, logicalSize, enabled, warmFallback, drawableSize);
}

void TerrainEngine::invalidate() { impl_->invalidate(); }

void TerrainEngine::invalidateRegions(std::span<const TerrainTileId> domains) { impl_->invalidateRegions(domains); }

void TerrainEngine::setDetailDomains(std::span<const TerrainTileId> domains) { impl_->setDetailDomains(domains); }

} // namespace chart
