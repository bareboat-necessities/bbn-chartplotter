/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "charts/chart_plan.hpp"
#include "charts/charts.hpp"
#include "charts/safety_preparation.hpp"
#include "scheduler/scheduler.hpp"

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <map>
#include <mutex>
#include <optional>
#include <thread>
#include <utility>

namespace chart {

class WorkerPool;
std::size_t decodedChartBudget(unsigned cacheMiB);

struct ChartMemoryStatus {
    std::size_t bytes{};
    std::size_t budget{};
    std::size_t limited{};
};

struct LoadUpdate {
    // Newly decoded charts. They become resident; the plan decides whether they are drawn.
    std::vector<Chart> charts;
    std::vector<std::string> retiredCells;
    // The newest selection since the last update, if any.
    std::optional<DesiredCharts> desired;
    // Cells that could not be loaded, with the generation current at the time.
    std::vector<std::pair<std::string, std::uint64_t>> failedCells;
    std::vector<std::pair<std::string, std::uint64_t>> resourceLimitedCells;
    std::map<std::string, std::string, std::less<>> resourceLimits;
    std::optional<ChartMemoryStatus> memory;
    std::optional<bool> diskCacheOverBudget;
    std::optional<SafetyPreparationStatus> safety;
    std::optional<LoadProgress> progress;
    std::optional<Bounds> inventoryBounds;
    std::optional<std::vector<Bounds>> peruHints;
    std::map<std::string, RefreshStatus, std::less<>> refresh;
    std::string error;
    // A loading attempt ended. Its coverage can still be incomplete.
    bool finished{};
};

// Created and read on the SDL thread. Its worker only talks to SDL via
// SDL_PushEvent, and joins before the window and SDL are torn down.
class BackgroundLoader {
public:
    BackgroundLoader(WorkerPool& preparation, ChartSources sources, bool followViewport, bool pinStartupCells,
                     unsigned cacheMiB = 0, bool warmCachedMeshes = true, std::function<void()> notify = {});
    ~BackgroundLoader() = default;
    void cancel() { worker_.request_stop(); }

    // True when an overlapping vector selection can be applied before drawing.
    bool requestViewport(NoaaViewport viewport, std::optional<ChartProviderSelection> providers = {});
    void requestSafety(SafetyConfiguration configuration, NoaaViewport viewport);
    void protectDisplayedCharts(std::span<const ActiveChart> charts);
    std::optional<LoadUpdate> take();
    // Visible while a view is settling or its charts load, background while
    // cached or nearby charts are warmed.
    [[nodiscard]] Activity activity() const;
private:
    struct LoaderResidency;
    struct CachedMeshSweep;
    struct Session;
    struct ViewRequest {
        NoaaViewport viewport;
        std::chrono::steady_clock::time_point requested;
        bool operator==(const ViewRequest&) const = default;
    };

    void wake();
    // Adds to the pending update. Requires mutex_; returns true if the main loop needs waking.
    template <class Update>
    bool stage(Update&& update);
    template <class Update>
    void publish(Update&& update);
    // Starts a new generation of desired charts. Requires mutex_.
    void stageDesired(const NoaaViewport& viewport, NoaaViewSelection& selection, bool reselect = false);
    void load(WorkerPool& preparation, ChartSources sources, std::stop_token stop);
    // Publish the next view and cancel obsolete work. A useful in-flight
    // read-ahead transfer can finish without preparing the old page.
    void watch(std::stop_token done, const ChartSources& sources, CellCancellation& cells,
               const std::vector<std::string>& unavailable, std::span<const ChartInventoryCell> local,
               ChartProviderSelection providers, std::span<const std::string> pending,
               const std::function<bool(const std::string&, const NoaaViewport&)>& pinnedOnScreen,
               const std::function<bool(const std::string&, const NoaaViewport&)>& resident);

    const std::function<void()> notify_;
    const std::uint32_t wakeEvent_;
    const bool followViewport_;
    const bool pinStartupCells_;
    const bool warmCachedMeshes_;
    const std::size_t cacheBytes_;
    const std::shared_ptr<ResourceManager> resources_;
    // Visible pinned inputs. Only the loader thread changes this between batches.
    std::vector<std::string> pinned_;
    // The newest desired charts lead the residency order, even if a prior batch is finishing.
    std::vector<std::string> desiredCells_;
    std::vector<std::string> predictedCells_;
    std::unordered_set<std::string> displayedCharts_;
    bool desiredReselected_{};
    // A single transaction may stage several updates. Deliver the wake once
    // the entire batch is visible, including on early returns or wait().
    struct UpdateMutex {
        BackgroundLoader& loader;
        std::mutex mutex;
        bool pending{};
        void lock() { mutex.lock(); }
        void unlock() noexcept {
            const bool notify = pending;
            pending = false;
            mutex.unlock();
            if (notify) loader.wake();
        }
    };
    mutable UpdateMutex mutex_{*this, {}};
    // condition_variable_any may hold a private mutex while releasing its
    // caller's lock. Flush a staged wake first, then evaluate the predicate
    // again under the loader lock so a host response cannot be lost.
    struct Updates {
        std::condition_variable_any ready;
        using Lock = std::unique_lock<UpdateMutex>;
        static void flush(Lock& lock) {
            if (lock.mutex()->pending) {
                lock.unlock();
                lock.lock();
            }
        }
        void notify_all() noexcept { ready.notify_all(); }
        template<class... Args> bool wait(Lock& lock, Args&&... args) {
            flush(lock);
            return ready.wait(lock, std::forward<Args>(args)...);
        }
        template<class... Args> bool wait_until(Lock& lock, Args&&... args) {
            flush(lock);
            return ready.wait_until(lock, std::forward<Args>(args)...);
        }
        template<class... Args> bool wait_for(Lock& lock, Args&&... args) {
            flush(lock);
            return ready.wait_for(lock, std::forward<Args>(args)...);
        }
    } changed_;
    std::size_t viewportPackGeneration_;
    std::optional<ViewRequest> viewport_;
    std::optional<ChartProviderSelection> pendingProviders_;
    std::optional<NoaaViewport> loadingViewport_;
    SafetyConfiguration safety_;
    bool viewportPending_{};
    bool starting_{true};
    bool warmingCachedMesh_{};
    bool watchingReadAhead_{};
    Activity activity_{Activity::visible};
    std::stop_source viewportStop_;
    std::stop_source meshStop_{std::nostopstate};
    std::uint64_t generation_{};
    std::optional<LoadUpdate> updates_;
    std::jthread worker_;
};

} // namespace chart
