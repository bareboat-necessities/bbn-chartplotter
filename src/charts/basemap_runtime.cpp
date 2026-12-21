/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "platform/files.hpp"
#include "charts/basemap_runtime.hpp"
#include "charts/pack_roots.hpp"

#include "charts/basemap_mesh.hpp"
#include "charts/cache.hpp"
#include "charts/chart_plan.hpp"
#include "core/navigation.hpp"
#include "downloader/http_fetch.hpp"
#include "scheduler/resource_manager.hpp"
#include "scheduler/worker_pool.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <future>
#include <iostream>
#include <map>
#include <mutex>
#include <ranges>
#include <set>
#include <sstream>
#include <stop_token>
#include <syncstream>
#include <thread>
#include <tuple>
#include <utility>

#include <sys/stat.h>
#ifndef _WIN32
#include <unistd.h>
#endif

namespace chart {
namespace {

using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;
constexpr std::array levels{BasemapResolution::crude, BasemapResolution::low, BasemapResolution::medium,
                            BasemapResolution::high, BasemapResolution::full};
constexpr std::array<std::string_view, levels.size()> levelNames{"crude", "low", "medium", "high", "full"};
constexpr std::array scaleBoundaries{25'000'000.0, 1'000'000.0, 50'000.0};
constexpr std::size_t maxVisiblePages = 768;
constexpr std::size_t maxNearbyPages = 48;
constexpr std::size_t minimumResidentPages = 160;
constexpr std::size_t maximumReadBatch = 192;
constexpr auto inventoryInterval = 4s;
constexpr std::size_t mebibyte = 1U << 20;

std::size_t resolutionIndex(BasemapResolution value) { return static_cast<std::size_t>(value); }

bool intersects(const ViewFootprint& footprint, Bounds bounds) {
    return std::ranges::any_of(footprint.shifts(bounds), [&](double shift) {
        return footprint.intersects(bounds, shift);
    });
}

struct FileStamp {
    chart::platform::Inode inode{};
    chart::platform::Device device{};
    chart::platform::Offset bytes{};
    decltype(timespec::tv_sec) seconds{};
    decltype(timespec::tv_nsec) nanoseconds{};
    bool operator==(const FileStamp&) const = default;
};

using InventoryStamp = std::array<FileStamp, levels.size()>;

InventoryStamp stamp(const std::filesystem::path& cache) {
    InventoryStamp result{};
    for (const auto level : levels) {
        chart::platform::FileInfo info{};
        if (chart::platform::stat(preparedBasemapPath(cache, level).c_str(), &info) == 0) {
            result[resolutionIndex(level)] = {info.st_ino, info.st_dev, info.st_size,
                                              info.st_mtim.tv_sec, info.st_mtim.tv_nsec};
        }
    }
    return result;
}

class Wakeup {
public:
    explicit Wakeup(std::function<void()> callback) : callback_(std::move(callback)) {}

    void signal() {
        const std::lock_guard lock(mutex_);
        if (std::exchange(queued_, true) || !callback_) return;
        try {
            callback_();
        } catch (const std::exception&) {
            // The UI's ordinary polling remains available if delivery fails.
        }
    }

    void consume() {
        const std::lock_guard lock(mutex_);
        queued_ = false;
    }

    void close() {
        const std::lock_guard lock(mutex_);
        callback_ = {};
    }

private:
    std::mutex mutex_;
    std::function<void()> callback_;
    bool queued_{};
};

// The producer waits on network I/O and on the shared geometry workers. It
// must never occupy one of those workers (including on a single-worker Pi).
class BackgroundInstall {
public:
    BackgroundInstall(WorkerPool& workers, const std::filesystem::path& cache, const ResourceManager& resources,
                      const std::shared_ptr<Wakeup>& wake)
        : workers_(workers), cache_(cache), resources_(resources), wake_(wake),
          worker_([this](std::stop_token stop) { run(stop); }) {}

    void setIdle(bool idle) {
        const std::lock_guard lock(mutex_);
        if (idle_ == idle) return;
        idle_ = idle;
        if (idle) changed_.notify_one();
        else transfer_.request_stop();
    }

    bool takePublication() { return published_.exchange(false); }

private:
    bool waitForIdle(std::stop_token stop) {
        std::unique_lock lock(mutex_);
        return changed_.wait(lock, stop, [&] { return idle_; }) && !stop.stop_requested();
    }

    std::optional<BasemapSource> install(BasemapResolution level, std::stop_token stop) {
        const auto installed = installedBasemapSources(cache_, stop);
        const auto existing = std::ranges::find(installed, level, &BasemapSource::resolution);
        if (existing != installed.end()) return *existing;
        // Interrupt transfers when a new viewport needs the network. Do not
        // discard ongoing extraction or triangulation on every camera change.
        std::stop_source attempt;
        std::stop_callback cancel(stop, [&] { attempt.request_stop(); });
        const auto progress = [&](const BasemapSourceProgress& update) {
            const std::lock_guard lock(mutex_);
            if (update.phase == BasemapSourcePhase::downloading || update.phase == BasemapSourcePhase::catalogue) {
                transfer_ = attempt;
                if (!idle_) transfer_.request_stop();
            } else {
                transfer_ = std::stop_source(std::nostopstate);
            }
        };
        try {
            const auto sources = installBasemapSources(cache_, level, false, false, attempt.get_token(),
                                                       &resources_, progress, {.downloadJobs = 1, .singleLevel = true});
            const auto source = std::ranges::find(sources, level, &BasemapSource::resolution);
            if (source == sources.end()) throw std::runtime_error("Missing installed basemap source");
            return *source;
        } catch (const std::exception&) {
            // Cancellation can race the final HTTP callback, leaving a
            // complete archive for the next attempt instead of a partial one.
            if (attempt.stop_requested()) return {};
            throw;
        }
    }

    void run(std::stop_token stop) {
        // This dedicated thread handles extraction, GDAL reads and SQLite
        // writes. Use the same optional memory limits as chart prefetch.
        scheduler_detail::runningPriority = Priority::nearbyChart;
        chart::platform::lowerThreadPriority(); // Best effort; scheduler and memory limits still apply.
        for (const auto level : levels | std::views::drop(1)) {
            auto delay = 2s;
            const auto report = [&](const std::exception& error) {
                if (!stop.stop_requested()) {
                    std::osyncstream(std::clog) << "Background basemap " << basemapResolutionName(level)
                                               << " deferred: " << error.what() << '\n';
                }
            };
            while (waitForIdle(stop)) {
                try {
                    if (std::ranges::any_of(packRoots(), [level](const auto& root) {
                            return root.parent_path().filename() == "world-shapes" &&
                                   std::filesystem::is_regular_file(preparedBasemapPath(root, level));
                        })) break;
                    // The installer releases operation.lock before preparation
                    // retakes it to verify and publish the new generation.
                    const auto source = install(level, stop);
                    if (!source) continue;
                    if (!waitForIdle(stop)) return;
                    const auto stats = prepareBasemap(cache_, *source, workers_, resources_, stop);
                    if (!stats.reused) {
                        published_ = true;
                        if (wake_) wake_->signal();
                        std::osyncstream(std::clog) << "Background basemap " << basemapResolutionName(level)
                                                   << " ready\n";
                    }
                    break;
                } catch (const ResourcePressure& error) {
                    report(error);
                } catch (const RetryableDownloadError& error) {
                    report(error);
                } catch (const std::exception& error) {
                    report(error);
                    return;
                }
                std::unique_lock lock(mutex_);
                changed_.wait_for(lock, stop, delay, [] { return false; });
                delay = std::min(300s, delay * 2);
            }
            if (stop.stop_requested()) return;
        }
    }

    WorkerPool& workers_;
    const std::filesystem::path& cache_;
    const ResourceManager& resources_;
    const std::shared_ptr<Wakeup> wake_;
    std::atomic<bool> published_{};
    std::mutex mutex_;
    std::condition_variable_any changed_;
    bool idle_{true};
    std::stop_source transfer_{std::nostopstate};
    std::jthread worker_;
};

template <typename Result>
struct Scheduled {
    Scheduler::JobId id{};
    std::future<Result> future;
};

template <typename Work>
auto trySubmit(WorkerPool& workers, Priority priority, const std::shared_ptr<Wakeup>& wake, Work&& work) {
    using Result = std::invoke_result_t<Work>;
    Scheduled<Result> result;
    auto task = std::make_shared<std::packaged_task<Result()>>(std::forward<Work>(work));
    if (const auto id = workers.tryPostTracked(priority, [task, wake] {
        (*task)();
        if (wake) wake->signal();
    })) {
        result = {*id, task->get_future()};
    }
    return result;
}

template <typename Result>
bool ready(const std::future<Result>& future) {
    return future.valid() && future.wait_for(0s) == std::future_status::ready;
}

struct PageKey {
    std::uint64_t generation{};
    BasemapResolution resolution{};
    int x{}, y{};
    std::uint32_t subdivision{};

    auto operator<=>(const PageKey&) const = default;
};

struct PageRequest {
    PageKey key;
    BasemapPage page;
    bool visible{};
    double distance{};
};

struct DecodedPage {
    std::shared_ptr<const Chart> geometry;
    ChartCacheReadStatistics reads;
    double milliseconds{};
    bool resourceLimited{};
};

DecodedPage decode(const BasemapMeshStore& store, const BasemapPage& page, const ResourceManager* resources,
                   std::stop_token stop) {
    DecodedPage result;
    if (stop.stop_requested()) return result;
    const auto start = Clock::now();
    try {
        auto geometry = store.read(page, resources, stop, &result.reads);
        if (!stop.stop_requested() && !geometry.tiles.empty()) {
            result.geometry = std::make_shared<Chart>(std::move(geometry));
        }
    } catch (const ResourcePressure&) {
        result.resourceLimited = true;
    } catch (const std::exception&) {
        // A missing, invalid or replaced frame is handled with coarser coverage.
    }
    result.milliseconds = std::chrono::duration<double, std::milli>(Clock::now() - start).count();
    return result;
}

} // namespace

BasemapResolution basemapResolutionForScale(double denominator, std::optional<BasemapResolution> previous) {
    if (!std::isfinite(denominator) || denominator <= 0) return BasemapResolution::crude;
    // Crude remains available to the fallback search but is never the target.
    constexpr std::size_t first = 1;
    auto level = previous ? std::max(first, resolutionIndex(*previous)) : first;
    const auto closer = previous ? 0.85 : 1.0;
    while (level + 1 < levels.size() && denominator <= scaleBoundaries[level - first] * closer) ++level;
    while (level > first && denominator > scaleBoundaries[level - first - 1] * 1.15) --level;
    return levels[level];
}

class BasemapRuntime::Impl {
public:
    Impl(WorkerPool& workers, std::filesystem::path cache, std::shared_ptr<ResourceManager> resources, bool enabled,
         std::function<void()> wake)
        : workers_(workers), cachePath_(std::move(cache)), resources_(std::move(resources)), enabled_(enabled),
          cpuLimit_(cpuLimit(resources_.get())), readers_(readerCount(resources_.get(), workers.size())),
          wake_(enabled && wake ? std::make_shared<Wakeup>(std::move(wake)) : nullptr) {}

    ~Impl() {
        install_.reset();
        if (wake_) wake_->close();
        if (discovery_.future.valid()) workers_.cancelQueued(discovery_.id);
        for (auto& batch : pending_) {
            for (auto& read : batch.reads) read.stop.request_stop();
            workers_.cancelQueued(batch.job.id);
        }
    }

    bool update(View view, Point logical, double metresPerDrawablePixel);
    void updateInstallation(bool chartsIdle) {
        if (!enabled_ || !resources_) return;
        if (install_) install_->setIdle(chartsIdle);
        else if (chartsIdle) install_.emplace(workers_, cachePath_, *resources_, wake_);
    }
    bool confirmPresentation(bool complete, std::span<const Chart* const> replaced);
    bool degradeForGpu(std::span<const Chart* const> presented);
    [[nodiscard]] bool settled() const { return !enabled_ || (inventoryScanned_ && renderSet_.targetComplete); }
    [[nodiscard]] const BasemapRenderSet& renderSet() const { return renderSet_; }
    [[nodiscard]] std::string profileReport() const;

private:
    struct Discovery {
        InventoryStamp stamp;
        std::shared_ptr<const BasemapMeshStore> store;
    };
    struct PageRead {
        PageKey key;
        BasemapPage page;
        std::stop_source stop;
    };
    using ReadResults = std::vector<DecodedPage>;
    struct Pending {
        std::vector<PageRead> reads;
        Scheduled<ReadResults> job;
        Priority priority{};
    };
    struct Resident {
        std::shared_ptr<const Chart> geometry;
        std::size_t bytes{};
        std::uint64_t used{};
    };
    struct ResourceBackoff {
        BasemapResolution level;
        std::uint64_t releaseSequence{};
        Clock::time_point retryAt{};
        unsigned failures{};
        bool trial{};
    };

    static std::size_t cpuLimit(const ResourceManager* resources) {
        const auto budget = resources ? resources->snapshot().budget : ResourceBudgets{};
        const auto available = budget.cpuBytes - std::min(budget.cpuBytes, budget.temporaryBytes);
        return std::min(available / 4, (budget.sharedBytes ? 32U : 64U) * mebibyte);
    }
    static unsigned readerCount(const ResourceManager* resources, unsigned workers) {
        return std::min(workers, resources && resources->snapshot().budget.sharedBytes ? 2U : 4U);
    }
    bool discover();
    void replan(View view, Point logical, double metresPerDrawablePixel);
    void updateQueuedReads();
    void collect();
    void collectPage(const PageRead& read, DecodedPage result);
    void schedule();
    [[nodiscard]] Priority priorityFor(const PageRequest& request) const;
    bool publish();
    void releaseUnused(std::size_t byteLimit, bool pressure, std::size_t incomingPages = 0);
    void limitResolution(BasemapResolution failed, bool resourceLimited);
    [[nodiscard]] bool mayRetry() const;

    WorkerPool& workers_;
    const std::filesystem::path cachePath_;
    const std::shared_ptr<ResourceManager> resources_;
    const bool enabled_;
    const std::size_t cpuLimit_;
    const unsigned readers_;
    const std::shared_ptr<Wakeup> wake_;
    std::optional<BackgroundInstall> install_;
    Scheduled<Discovery> discovery_;
    std::optional<InventoryStamp> stamp_;
    Clock::time_point nextDiscovery_{};
    std::shared_ptr<const BasemapMeshStore> store_;
    std::array<std::uint64_t, levels.size()> generations_{};
    bool inventoryScanned_{};
    std::optional<View> view_;
    Point logical_;
    double metresPerDrawablePixel_{};
    std::optional<BasemapResolution> desiredLevel_;
    std::optional<BasemapResolution> activeLevel_;
    std::optional<BasemapResolution> unreadableLevel_;
    std::optional<ResourceBackoff> backoff_;
    std::uint64_t plannedGeneration_{};
    Point blockedCenter_;
    bool planDirty_{};
    bool renderDirty_{true};
    std::vector<PageRequest> requests_;
    std::vector<PageKey> visibleKeys_;
    std::set<PageKey> requested_;
    std::vector<Pending> pending_;
    std::set<PageKey> pendingKeys_;
    std::map<PageKey, Resident> resident_;
    std::vector<std::shared_ptr<const Chart>> retained_;
    std::optional<std::set<const Chart*>> gpuFallbackPages_;
    std::set<const Chart*> pins_;
    BasemapRenderSet renderSet_;
    std::size_t residentBytes_{};
    std::size_t visibleCount_{};
    std::uint64_t sequence_{};
    std::uint64_t cacheHits_{}, reads_{}, cancelled_{}, evictions_{}, failures_{};
    std::size_t resourceLimited_{}, compressedBytes_{}, framesRead_{};
    std::array<double, 256> readTimes_{};
    std::size_t readSamples_{};
    std::optional<Clock::time_point> viewportSince_;
    std::array<double, 256> presentTimes_{};
    std::size_t presentSamples_{};
};

bool BasemapRuntime::Impl::discover() {
    bool changed = false;
    if (ready(discovery_.future)) {
        try {
            auto result = discovery_.future.get();
            if (result.store) {
                for (const auto level : levels) {
                    if (!store_ || result.store->identity(level) != store_->identity(level)) {
                        ++generations_[resolutionIndex(level)];
                        changed = true;
                    }
                }
                store_ = std::move(result.store);
                if (changed) {
                    unreadableLevel_.reset();
                    backoff_.reset();
                }
            }
            // Partial mounts still serve their coarser readers. Probe the same
            // files again so memory pressure cannot permanently hide a level.
            if (store_ && store_->resourceLimited()) stamp_.reset();
            else stamp_ = result.stamp;
        } catch (const std::exception&) {
            // Keep a previously opened generation available after a failed probe.
        }
        renderDirty_ |= !inventoryScanned_;
        inventoryScanned_ = true;
        nextDiscovery_ = Clock::now() + inventoryInterval;
    }
    // A publication racing an older inventory probe must survive that probe.
    if (!discovery_.future.valid() && install_ && install_->takePublication()) nextDiscovery_ = {};
    if (!discovery_.future.valid() && Clock::now() >= nextDiscovery_) {
        discovery_ = trySubmit(workers_, inventoryScanned_ ? Priority::nearbyBasemap : Priority::visibleBasemap, wake_,
            [cache = cachePath_, previous = stamp_, resources = resources_, active = store_] {
                Discovery result{stamp(cache), {}};
                if (!previous || result.stamp != *previous) {
                    result.store = std::make_shared<BasemapMeshStore>(cache, resources.get(), active.get());
                }
                return result;
            });
    }
    return changed;
}

void BasemapRuntime::Impl::limitResolution(BasemapResolution failed, bool resourceLimited) {
    if (resourceLimited) {
        if (backoff_ && !backoff_->trial && failed >= backoff_->level) return;
        const auto failures = backoff_ ? std::min(backoff_->failures + 1, 5U) : 0U;
        backoff_ = ResourceBackoff{backoff_ ? std::min(backoff_->level, failed) : failed,
            resources_ ? resources_->snapshot().releaseSequence : 0,
            Clock::now() + (250ms * (1U << failures)), failures};
    } else {
        if (unreadableLevel_ && failed >= *unreadableLevel_) return;
        unreadableLevel_ = failed;
        if (backoff_ && failed <= backoff_->level) backoff_.reset();
    }
    blockedCenter_ = view_->center;
    planDirty_ = true;
}

bool BasemapRuntime::Impl::mayRetry() const {
    return backoff_ && !backoff_->trial && Clock::now() >= backoff_->retryAt && resources_ &&
        backoff_->releaseSequence != resources_->snapshot().releaseSequence;
}

void BasemapRuntime::Impl::replan(View view, Point logical, double metresPerDrawablePixel) {
    planDirty_ = false;
    renderDirty_ = true;
    auto desired = basemapResolutionForScale(displayedScale(view, metresPerDrawablePixel), desiredLevel_);
    // A move into a different geographic footprint can retry finer pages.
    const double move = std::hypot(std::remainder(view.center.x - blockedCenter_.x, worldWidth),
                                   view.center.y - blockedCenter_.y);
    if (desired != desiredLevel_ || move > view.metersPerPixel * 0.35 * std::min(logical.x, logical.y)) {
        unreadableLevel_.reset();
        backoff_.reset();
    }
    desiredLevel_ = desired;
    const ViewFootprint footprint(view, logical);
    const auto margin = std::min(64.0, 0.16 * std::min(logical.x, logical.y));
    const ViewFootprint nearby(view, logical, margin);

    requests_.clear();
    requested_.clear();
    visibleCount_ = 0;
    std::optional<BasemapResolution> active;
    std::uint64_t generation{};
    if (store_) {
        for (const auto level : levels | std::views::reverse) {
            if (level > desired || (unreadableLevel_ && level >= *unreadableLevel_) ||
                (backoff_ && !backoff_->trial && level >= backoff_->level) || !store_->available(level)) continue;
            // Low has a 5-degree grid. Allow a whole world of small pages
            // while retaining the tighter cap for expensive finer meshes.
            const auto limit = level == BasemapResolution::low ? 72 * 36 : maxVisiblePages;
            const auto visible = store_->pages(level, footprint.bounds(), limit + 1);
            if (visible.size() > limit) continue;
            active = level;
            generation = generations_[resolutionIndex(level)];
            for (const auto& page : visible) {
                if (!intersects(footprint, page.bounds)) continue;
                const PageKey key{generation, page.resolution, page.x, page.y, page.subdivision};
                requested_.insert(key);
                requests_.push_back({key, page, true, screenDistance(view, page.bounds)});
            }
            visibleCount_ = requests_.size();
            const auto neighbors = store_->pages(level, nearby.bounds(), limit + maxNearbyPages + 1);
            for (const auto& page : neighbors) {
                const PageKey key{generation, page.resolution, page.x, page.y, page.subdivision};
                if (requested_.contains(key) || !intersects(nearby, page.bounds)) continue;
                requested_.insert(key);
                requests_.push_back({key, page, false, screenDistance(view, page.bounds)});
            }
            std::ranges::sort(requests_, {}, [](const PageRequest& request) {
                return std::tuple{!request.visible, request.distance, request.key};
            });
            if (requests_.size() > visibleCount_ + maxNearbyPages) {
                for (const auto& request : std::span{requests_}.subspan(visibleCount_ + maxNearbyPages)) {
                    requested_.erase(request.key);
                }
                requests_.resize(visibleCount_ + maxNearbyPages);
            }
            break;
        }
    }
    std::vector<PageKey> visibleKeys;
    visibleKeys.reserve(visibleCount_);
    for (const auto& request : requests_ | std::views::take(visibleCount_)) visibleKeys.push_back(request.key);
    std::ranges::sort(visibleKeys);
    if (visibleKeys_ != visibleKeys) {
        visibleKeys_ = std::move(visibleKeys);
        if (!visibleKeys_.empty() && !viewportSince_) viewportSince_ = Clock::now();
    }
    if (visibleKeys_.empty() && inventoryScanned_) viewportSince_.reset();
    const auto oldLevel = std::exchange(activeLevel_, active);
    const auto oldGeneration = std::exchange(plannedGeneration_, generation);
    if (oldLevel != active || oldGeneration != generation) {
        retained_.clear();
        for (const auto& page : renderSet_.pages) {
            if (!gpuFallbackPages_ || gpuFallbackPages_->contains(page.geometry.get())) retained_.push_back(page.geometry);
        }
    }
    gpuFallbackPages_.reset();
    std::erase_if(retained_, [&](const auto& page) { return !intersects(nearby, page->bounds); });
    pins_.clear();
    for (const auto& page : retained_) pins_.insert(page.get());
    ++sequence_;
    for (const auto& request : requests_) {
        if (const auto found = resident_.find(request.key); found != resident_.end()) {
            ++cacheHits_;
            found->second.used = sequence_;
            if (request.visible) pins_.insert(found->second.geometry.get());
        }
    }
    updateQueuedReads();
    releaseUnused(cpuLimit_, false);
}

void BasemapRuntime::Impl::updateQueuedReads() {
    for (auto batch = pending_.begin(); batch != pending_.end();) {
        std::optional<Priority> next;
        for (auto& read : batch->reads) {
            if (!requested_.contains(read.key)) {
                if (read.stop.request_stop()) ++cancelled_;
                continue;
            }
            const auto request = std::ranges::find(requests_, read.key, &PageRequest::key);
            if (request != requests_.end() && !read.stop.stop_requested()) {
                const auto priority = priorityFor(*request);
                if (!next || priority < *next) next = priority;
            }
        }
        if (!next && workers_.cancelQueued(batch->job.id)) {
            for (const auto& read : batch->reads) pendingKeys_.erase(read.key);
            batch = pending_.erase(batch);
            continue;
        }
        if (next && *next != batch->priority && workers_.prioritize(batch->job.id, *next)) batch->priority = *next;
        ++batch;
    }
}

void BasemapRuntime::Impl::releaseUnused(std::size_t byteLimit, bool pressure, std::size_t incomingPages) {
    const auto pageLimit = std::max(minimumResidentPages, 2 * visibleCount_ + maxNearbyPages);
    const auto needsRoom = [&] { return residentBytes_ > byteLimit || resident_.size() + incomingPages > pageLimit; };
    if (!pressure && !needsRoom()) return;
    struct Eviction {
        decltype(resident_)::iterator entry;
        bool active{}, nearby{};
        double distance{};
    };
    std::vector<Eviction> evictable;
    for (auto item = resident_.begin(); item != resident_.end(); ++item) {
        if (!pins_.contains(item->second.geometry.get())) {
            evictable.push_back({item, item->first.generation == plannedGeneration_ && item->first.resolution == activeLevel_,
                requested_.contains(item->first), screenDistance(*view_, item->second.geometry->bounds)});
        }
    }
    std::ranges::sort(evictable, {}, [](const auto& item) {
        return std::tuple{item.active, item.nearby, -item.distance, item.entry->second.used};
    });
    std::size_t retired{};
    for (const auto& item : evictable) {
        if (!pressure && !needsRoom()) break;
        residentBytes_ -= item.entry->second.bytes;
        resident_.erase(item.entry);
        ++retired;
    }
    evictions_ += retired;
    if (resources_ && retired) resources_->recordEvictions(retired);
}

void BasemapRuntime::Impl::collect() {
    for (auto batch = pending_.begin(); batch != pending_.end();) {
        if (!ready(batch->job.future)) {
            ++batch;
            continue;
        }
        auto results = batch->job.future.get();
        for (std::size_t i = 0; i < results.size(); ++i) {
            collectPage(batch->reads[i], std::move(results[i]));
        }
        // A batch reaching its decoded byte limit leaves the tail eligible
        // for rescheduling at the current viewport priority.
        for (std::size_t i = results.size(); i < batch->reads.size(); ++i) {
            pendingKeys_.erase(batch->reads[i].key);
        }
        batch = pending_.erase(batch);
    }
}

void BasemapRuntime::Impl::collectPage(const PageRead& read, DecodedPage result) {
    pendingKeys_.erase(read.key);
    ++reads_;
    compressedBytes_ += result.reads.compressedBytesRead;
    framesRead_ += result.reads.tileFramesRead;
    if (result.milliseconds > 0) readTimes_[readSamples_++ % readTimes_.size()] = result.milliseconds;
    if (read.stop.stop_requested() || !requested_.contains(read.key)) return;
    const auto request = std::ranges::find(requests_, read.key, &PageRequest::key);
    if (request == requests_.end()) return;
    const auto bytes = result.geometry ? chart::residentBytes(*result.geometry) : 0;
    if (result.geometry) {
        releaseUnused(cpuLimit_ - std::min(bytes, cpuLimit_), false, 1);
        if (bytes <= cpuLimit_ - std::min(cpuLimit_, residentBytes_)) {
            if (request->visible) {
                pins_.insert(result.geometry.get());
                renderDirty_ = true;
            }
            residentBytes_ += bytes;
            resident_.emplace(read.key, Resident{std::move(result.geometry), bytes, sequence_});
            return;
        }
        result.resourceLimited = true;
    }
    if (result.resourceLimited) ++resourceLimited_;
    else ++failures_;
    requested_.erase(read.key);
    if (request->visible) limitResolution(read.key.resolution, result.resourceLimited);
}

Priority BasemapRuntime::Impl::priorityFor(const PageRequest& request) const {
    if (!request.visible) return Priority::nearbyBasemap;
    return retained_.empty() ? Priority::visibleBasemap : Priority::basemapUpgrade;
}

void BasemapRuntime::Impl::schedule() {
    if (!store_ || pending_.size() >= readers_) return;
    const bool haveMissing = std::ranges::any_of(requests_ | std::views::take(visibleCount_),
        [&](const PageRequest& request) { return !resident_.contains(request.key) && requested_.contains(request.key); });
    const auto needsRead = [&](const PageRequest& request) {
        return requested_.contains(request.key) && !resident_.contains(request.key) && !pendingKeys_.contains(request.key);
    };
    auto next = requests_.begin();
    while (pending_.size() < readers_) {
        next = std::find_if(next, requests_.end(), needsRead);
        if (next == requests_.end()) break;
        if (!next->visible && (haveMissing || pending_.size() >= std::max(1U, readers_ / 2))) break;
        const auto priority = priorityFor(*next);
        // The render loop only collects completed work once per frame.
        // Give overview readers enough small pages to cover a world view
        // in a handful of frames. Keep speculative and fine reads individual.
        const auto level = next->page.resolution;
        const std::size_t limit = !next->visible ? 1 :
            level <= BasemapResolution::low ? maximumReadBatch :
            level == BasemapResolution::medium ? 64 : 1;
        std::vector<PageRead> reads;
        reads.reserve(limit);
        for (; next != requests_.end() && reads.size() < limit && priorityFor(*next) == priority; ++next) {
            if (needsRead(*next)) reads.push_back({next->key, next->page, {}});
        }
        auto job = trySubmit(workers_, priority, wake_, [store = store_, reads, resources = resources_] {
            ReadResults results;
            results.reserve(reads.size());
            std::size_t bytes = 0;
            for (const auto& read : reads) {
                auto& result = results.emplace_back(decode(*store, read.page, resources.get(), read.stop.get_token()));
                if (result.resourceLimited) break;
                if (result.geometry) bytes += chart::residentBytes(*result.geometry);
                if (bytes >= 2 * mebibyte) break;
            }
            return results;
        });
        if (!job.future.valid()) break;
        for (const auto& read : reads) pendingKeys_.insert(read.key);
        pending_.push_back({std::move(reads), std::move(job), priority});
    }
}

bool BasemapRuntime::Impl::publish() {
    if (!std::exchange(renderDirty_, false)) return false;
    BasemapRenderSet next;
    next.targetComplete = inventoryScanned_;
    std::vector<BasemapRenderPage> target;
    target.reserve(visibleCount_);
    std::set<const Chart*> active;
    for (const auto& request : requests_ | std::views::take(visibleCount_)) {
        if (const auto found = resident_.find(request.key); found != resident_.end()) {
            target.push_back({found->second.geometry, true});
            active.insert(found->second.geometry.get());
        } else {
            next.targetComplete = false;
        }
    }
    if (activeLevel_) {
        for (const auto& page : retained_) {
            if (!active.contains(page.get())) next.pages.push_back({page, false});
        }
    }
    // Keep a committed fallback during a pressure retry. A partial upgrade
    // could otherwise alternate with the fallback every time admission fails.
    if (!backoff_ || !backoff_->trial || next.targetComplete) {
        next.pages.insert(next.pages.end(), std::make_move_iterator(target.begin()), std::make_move_iterator(target.end()));
    }
    if (next == renderSet_) return false;
    renderSet_ = std::move(next);
    if (!activeLevel_) retained_.clear();
    return true;
}

bool BasemapRuntime::Impl::update(View view, Point logical, double metresPerDrawablePixel) {
    if (!enabled_ || logical.x <= 0 || logical.y <= 0 || !(view.metersPerPixel > 0) ||
        !std::isfinite(view.metersPerPixel) || !std::isfinite(view.center.x) || !std::isfinite(view.center.y)) return false;
    if (wake_) wake_->consume();
    const bool inventoryChanged = discover();
    if (mayRetry()) {
        backoff_->trial = true;
        planDirty_ = true;
    }
    const bool cameraChanged = view_ != view || logical_ != logical || metresPerDrawablePixel_ != metresPerDrawablePixel;
    if (cameraChanged && (!view_ || viewportSince_)) viewportSince_ = Clock::now();
    if (inventoryChanged || planDirty_ || cameraChanged) {
        view_ = view;
        logical_ = logical;
        metresPerDrawablePixel_ = metresPerDrawablePixel;
        replan(view, logical, metresPerDrawablePixel);
    }
    if (resources_ && resources_->snapshot().pressured()) releaseUnused(cpuLimit_, true);
    collect();
    if (planDirty_) replan(view, logical, metresPerDrawablePixel);
    schedule();
    return publish();
}

bool BasemapRuntime::Impl::confirmPresentation(bool complete, std::span<const Chart* const> replaced) {
    if (complete && renderSet_.targetComplete && backoff_ && backoff_->trial &&
        activeLevel_ && *activeLevel_ >= backoff_->level) backoff_.reset();
    if (complete && renderSet_.targetComplete && viewportSince_ && !visibleKeys_.empty()) {
        presentTimes_[presentSamples_++ % presentTimes_.size()] =
            std::chrono::duration<double, std::milli>(Clock::now() - *viewportSince_).count();
        viewportSince_.reset();
    }
    if (retained_.empty()) return false;
    const auto before = retained_.size();
    if (complete && renderSet_.targetComplete) retained_.clear();
    else if (!replaced.empty()) {
        std::erase_if(retained_, [&](const auto& page) { return std::ranges::find(replaced, page.get()) != replaced.end(); });
    }
    if (retained_.size() == before) return false;
    planDirty_ = true;
    return true;
}

bool BasemapRuntime::Impl::degradeForGpu(std::span<const Chart* const> presented) {
    if (!settled() || !activeLevel_ || !store_ ||
        std::ranges::none_of(levels, [&](auto level) { return level < *activeLevel_ && store_->available(level); })) {
        return false;
    }
    const auto budget = resources_ ? resources_->snapshot().budget : ResourceBudgets{};
    auto room = std::min(budget.gpuBytes / 8, (budget.sharedBytes ? 16U : 32U) * mebibyte);
    gpuFallbackPages_.emplace();
    // Keep previously committed lower coverage first and leave space for the
    // new representation. Natural Earth covers places outside retained pages.
    for (const auto& page : renderSet_.pages) {
        if (std::ranges::find(presented, page.geometry.get()) == presented.end()) continue;
        const auto bytes = chart::residentBytes(*page.geometry);
        if (bytes > room) continue;
        room -= bytes;
        gpuFallbackPages_->insert(page.geometry.get());
    }
    ++resourceLimited_;
    limitResolution(*activeLevel_, true);
    return true;
}

std::string BasemapRuntime::Impl::profileReport() const {
    std::ostringstream out;
    out << "Basemap runtime | resolution " << (activeLevel_ ? levelNames[resolutionIndex(*activeLevel_)] : "natural-earth");
    if (activeLevel_ && store_) out << " | version " << store_->version(*activeLevel_);
    const auto fallback = std::ranges::count(renderSet_.pages, false, &BasemapRenderPage::target);
    const auto totalHits = cacheHits_ + reads_;
    out << " | requested pages " << visibleCount_ << " | visible pages " << renderSet_.pages.size()
        << " | resident pages " << resident_.size() << " | pending pages " << pendingKeys_.size()
        << " | cancelled pages " << cancelled_ << " | decoded bytes " << residentBytes_
        << " | compressed bytes read " << compressedBytes_ << " | compressed frames read " << framesRead_
        << " | cache hit rate " << (totalHits ? 100.0 * cacheHits_ / totalHits : 0) << '%'
        << " | evictions " << evictions_ << " | unreadable pages " << failures_
        << " | resource-limited pages " << resourceLimited_ << " | fallback pages " << fallback;
    if (activeLevel_ != desiredLevel_ && desiredLevel_) out << " | desired " << levelNames[resolutionIndex(*desiredLevel_)];
    const auto percentile = [](auto sorted, std::size_t samples) {
        const auto count = std::min(samples, sorted.size());
        std::ranges::sort(std::span{sorted}.first(count));
        return sorted[(count * 95 + 99) / 100 - 1];
    };
    if (readSamples_) out << " | page read p95 ms " << percentile(readTimes_, readSamples_);
    if (presentSamples_) out << " | request-to-present p95 ms " << percentile(presentTimes_, presentSamples_);
    if (resources_) {
        const auto resource = resources_->snapshot();
        const auto category = static_cast<std::size_t>(ResourceKind::basemapTemporary);
        out << " | temporary bytes " << resource.bytes[category] << " | peak temporary bytes "
            << resource.peakBytes[category];
    }
    return out.str();
}

BasemapRuntime::BasemapRuntime(WorkerPool& workers, std::filesystem::path cacheDirectory,
                               std::shared_ptr<ResourceManager> resources, bool enabled, std::function<void()> wake)
    : impl_(std::make_unique<Impl>(workers, std::move(cacheDirectory), std::move(resources), enabled, std::move(wake))) {}
BasemapRuntime::~BasemapRuntime() = default;
bool BasemapRuntime::update(View view, Point logical, double metresPerDrawablePixel) {
    return impl_->update(view, logical, metresPerDrawablePixel);
}
void BasemapRuntime::updateInstallation(bool chartsIdle) { impl_->updateInstallation(chartsIdle); }
const BasemapRenderSet& BasemapRuntime::renderSet() const { return impl_->renderSet(); }
bool BasemapRuntime::usingOsm() const { return !renderSet().pages.empty(); }
bool BasemapRuntime::settled() const { return impl_->settled(); }
std::string BasemapRuntime::profileReport() const { return impl_->profileReport(); }
bool BasemapRuntime::confirmPresentation(bool complete, std::span<const Chart* const> replaced) {
    return impl_->confirmPresentation(complete, replaced);
}
bool BasemapRuntime::degradeForGpu(std::span<const Chart* const> presented) {
    return impl_->degradeForGpu(presented);
}

} // namespace chart
