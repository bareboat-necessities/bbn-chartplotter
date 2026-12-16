/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "scheduler/scheduler.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <stop_token>
#include <stdexcept>
#include <string_view>
#include <utility>
#include <vector>

namespace chart {

enum class ResourceKind {
    decodedChart, decodedFeatures, atlas, featureIndex, download, decompression, preparation,
    completedResult, relief, elevation, datum, gpuGeometry, gpuTexture, gpuStaging, gpuOther, disk,
    overlayGeometry, overlayRaster, query, topology, decodedBasemap, basemapIndex, basemapTemporary, count
};
inline constexpr auto resourceKindCount = static_cast<std::size_t>(ResourceKind::count);

inline constexpr std::array<std::string_view, resourceKindCount> resourceKindNames{
    "decoded charts", "decoded features", "symbol atlases", "feature index caches", "downloads", "decompression",
    "preparation", "completed results", "terrain height tiles", "elevation rasters", "datum models",
    "GPU geometry", "GPU textures", "GPU staging", "GPU attachments", "disk reservations",
    "overlay geometry", "overlay rasters", "query working memory", "topology", "decoded basemaps", "basemap indexes",
    "basemap read buffers"
};

class ResourcePressure : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

struct ResourceBudgets {
    std::size_t cpuBytes{512ULL << 20};
    std::size_t temporaryBytes{192ULL << 20};
    std::size_t gpuBytes{256ULL << 20};
    std::size_t diskBytes{std::numeric_limits<std::size_t>::digits > 32 ? 16ULL << 30 : 2ULL << 30};
    // Nonzero for devices where host and Vulkan allocations share physical RAM.
    std::size_t sharedBytes{};
};

struct ResourceSnapshot {
    // Speculative work must leave a quarter of each budget available.
    static constexpr std::size_t optionalCapacity(std::size_t capacity) {
        return capacity - capacity / 4;
    }

    ResourceBudgets budget;
    std::array<std::size_t, resourceKindCount> bytes{};
    std::array<std::size_t, resourceKindCount> peakBytes{};
    std::size_t cpuBytes{}, peakCpuBytes{};
    std::size_t temporaryBytes{}, peakTemporaryBytes{};
    std::size_t gpuBytes{}, peakGpuBytes{};
    std::size_t diskBytes{}, peakDiskBytes{};
    std::uintmax_t observedDiskBytes{}, peakObservedDiskBytes{};
    std::size_t pending{}, rejected{}, cancelled{}, evictionRequests{}, evictions{};
    std::size_t queuedResults{}, peakQueuedResults{};
    std::uint64_t releaseSequence{};
    std::size_t peakPending{};

    [[nodiscard]] bool pressured() const noexcept {
        const auto high = [](std::size_t used, std::size_t limit) {
            return limit != 0 && used >= limit - limit / 5;
        };
        return pending != 0 || high(temporaryBytes, budget.temporaryBytes) ||
            high(cpuBytes - temporaryBytes, budget.cpuBytes - std::min(budget.temporaryBytes, budget.cpuBytes)) ||
            high(gpuBytes, budget.gpuBytes) ||
            high(cpuBytes + gpuBytes, budget.sharedBytes);
    }
};

namespace resource_detail {

enum class Domain { cpu, temporary, gpu, disk, count };

constexpr Domain domain(ResourceKind kind) {
    switch (kind) {
    case ResourceKind::download:
    case ResourceKind::decompression:
    case ResourceKind::preparation:
    case ResourceKind::elevation:
    case ResourceKind::query:
    case ResourceKind::topology:
    case ResourceKind::basemapTemporary:
        return Domain::temporary;
    case ResourceKind::gpuGeometry:
    case ResourceKind::gpuTexture:
    case ResourceKind::gpuStaging:
    case ResourceKind::gpuOther:
        return Domain::gpu;
    case ResourceKind::disk:
        return Domain::disk;
    default:
        return Domain::cpu;
    }
}

struct State {
    using Queues = std::array<std::array<std::size_t, priorityCount>, static_cast<std::size_t>(Domain::count)>;

    explicit State(ResourceBudgets budget) : snapshot{budget} {}

    [[nodiscard]] bool fits(ResourceKind kind, std::size_t bytes, bool totalOnly = false) const {
        const auto enough = [&](std::size_t capacity, std::size_t used) {
            return bytes <= capacity - (totalOnly ? 0 : std::min(capacity, used));
        };
        const auto target = domain(kind);
        if (target != Domain::disk && snapshot.budget.sharedBytes != 0 &&
            !enough(snapshot.budget.sharedBytes, snapshot.cpuBytes + snapshot.gpuBytes)) return false;
        switch (target) {
        case Domain::cpu: {
            const auto temporary = std::min(snapshot.budget.cpuBytes, snapshot.budget.temporaryBytes);
            return enough(snapshot.budget.cpuBytes - temporary, snapshot.cpuBytes - snapshot.temporaryBytes);
        }
        case Domain::temporary:
            return enough(snapshot.budget.cpuBytes, snapshot.cpuBytes) &&
                enough(snapshot.budget.temporaryBytes, snapshot.temporaryBytes);
        case Domain::gpu: return enough(snapshot.budget.gpuBytes, snapshot.gpuBytes);
        case Domain::disk: return enough(snapshot.budget.diskBytes, snapshot.diskBytes);
        default: return false;
        }
    }

    [[nodiscard]] bool higherPriorityWaiting(ResourceKind kind, Priority priority) const {
        const auto target = domain(kind);
        const auto earlier = static_cast<std::size_t>(priority);
        for (std::size_t i = 0; i < earlier; ++i) {
            if (waiting[static_cast<std::size_t>(target)][i] != 0) return true;
            const bool cpu = target == Domain::cpu || target == Domain::temporary;
            if (cpu && waiting[static_cast<std::size_t>(target == Domain::cpu ? Domain::temporary : Domain::cpu)][i]) {
                return true;
            }
            if (snapshot.budget.sharedBytes != 0 && target != Domain::disk) {
                if (cpu && waiting[static_cast<std::size_t>(Domain::gpu)][i]) return true;
                if (target == Domain::gpu && (waiting[static_cast<std::size_t>(Domain::cpu)][i] ||
                                             waiting[static_cast<std::size_t>(Domain::temporary)][i])) return true;
            }
        }
        return false;
    }

    [[nodiscard]] bool leavesEssentialHeadroom(ResourceKind kind, std::size_t bytes, Priority priority,
                                                bool totalOnly = false) const {
        if (priority < Priority::visibleBasemap) return true;
        const auto enough = [&](std::size_t capacity, std::size_t used) {
            const auto optional = ResourceSnapshot::optionalCapacity(capacity);
            return bytes <= optional - (totalOnly ? 0 : std::min(used, optional));
        };
        switch (domain(kind)) {
        case Domain::cpu: {
            const auto capacity = snapshot.budget.cpuBytes -
                std::min(snapshot.budget.temporaryBytes, snapshot.budget.cpuBytes);
            const auto used = snapshot.cpuBytes - snapshot.temporaryBytes;
            if (enough(capacity, used)) return true;
            // A full chart cache can exceed the optional-work cutoff on its
            // own. Bound the visible grid set independently of pinned charts.
            // In the last 1/16 of the resident budget allow only a small set
            // for the viewport, keeping the final 1/64 for essential work.
            // fits() always enforces the joint host/Vulkan ceiling.
            if (kind != ResourceKind::relief || priority != Priority::visibleRelief) return false;
            const auto heights = snapshot.bytes[static_cast<std::size_t>(ResourceKind::relief)];
            const auto fitsVisible = [&](std::size_t allowance, std::size_t ceiling) {
                return bytes <= allowance - (totalOnly ? 0 : std::min(heights, allowance)) &&
                       bytes <= ceiling - (totalOnly ? 0 : std::min(used, ceiling));
            };
            return fitsVisible(std::min<std::size_t>(capacity / 32, 4U << 20), capacity - capacity / 16) ||
                   fitsVisible(std::min<std::size_t>(capacity / 64, 1U << 20), capacity - capacity / 64);
        }
        case Domain::temporary: return enough(snapshot.budget.temporaryBytes, snapshot.temporaryBytes);
        case Domain::gpu: return enough(snapshot.budget.gpuBytes, snapshot.gpuBytes);
        default: return true;
        }
    }

    void account(ResourceKind kind, std::size_t bytes, bool add) {
        const auto update = [&](std::size_t& value, std::size_t& peak) {
            if (add) value += bytes;
            else value -= bytes;
            peak = std::max(peak, value);
        };
        const auto index = static_cast<std::size_t>(kind);
        update(snapshot.bytes[index], snapshot.peakBytes[index]);
        switch (domain(kind)) {
        case Domain::temporary:
            update(snapshot.temporaryBytes, snapshot.peakTemporaryBytes);
            [[fallthrough]];
        case Domain::cpu: update(snapshot.cpuBytes, snapshot.peakCpuBytes); break;
        case Domain::gpu: update(snapshot.gpuBytes, snapshot.peakGpuBytes); break;
        case Domain::disk: update(snapshot.diskBytes, snapshot.peakDiskBytes); break;
        default: break;
        }
    }

    void release(ResourceKind kind, std::size_t bytes) {
        if (bytes == 0) return;
        const bool wasPressured = snapshot.pressured();
        account(kind, bytes, false);
        ++snapshot.releaseSequence;
        if (wasPressured) wakeSchedulerIfUnpressured();
    }

    // Each scheduler checks capacity under mutex and has its own wakeups.
    void wakeSchedulerIfUnpressured() {
        if (snapshot.pressured()) return;
        for (const auto& scheduler : schedulers) {
            if (const auto wake = scheduler.lock()) wake->notify_all();
        }
    }

    std::mutex mutex;
    std::condition_variable_any changed;
    std::vector<std::weak_ptr<std::condition_variable_any>> schedulers;
    ResourceSnapshot snapshot;
    Queues waiting{};
};

} // namespace resource_detail

class ResourceManager;

// Move the charge with its allocation and release it when its last reader or
// in-flight GPU frame retires.
class ResourceReservation {
public:
    ResourceReservation() = default;
    ResourceReservation(const ResourceReservation&) = delete;
    ResourceReservation& operator=(const ResourceReservation&) = delete;
    ResourceReservation(ResourceReservation&& other) noexcept = default;
    ResourceReservation& operator=(ResourceReservation&& other) noexcept {
        if (this != &other) {
            reset();
            state_ = std::move(other.state_);
            kind_ = other.kind_;
            bytes_ = other.bytes_;
        }
        return *this;
    }
    ~ResourceReservation() { reset(); }

    [[nodiscard]] std::size_t bytes() const { return state_ ? bytes_ : 0; }

    // Admit the next independently known part of a growing allocation.
    [[nodiscard]] bool tryGrow(std::size_t extra, Priority priority = currentJobPriority()) {
        if (!state_ || extra == 0) return true;
        const std::lock_guard lock(state_->mutex);
        if (!state_->fits(kind_, extra) || state_->higherPriorityWaiting(kind_, priority) ||
            !state_->leavesEssentialHeadroom(kind_, extra, priority)) {
            ++state_->snapshot.rejected;
            if (state_->fits(kind_, extra, true)) ++state_->snapshot.evictionRequests;
            return false;
        }
        state_->account(kind_, extra, true);
        bytes_ += extra;
        return true;
    }

    void shrink(std::size_t bytes) {
        if (!state_ || bytes >= bytes_) return;
        {
            const std::lock_guard lock(state_->mutex);
            state_->release(kind_, bytes_ - bytes);
            bytes_ = bytes;
        }
        state_->changed.notify_all();
    }

    // Reclassify an allocation already charged to the same budget domain.
    void reclassify(ResourceKind kind) {
        if (!state_ || kind >= ResourceKind::count || resource_detail::domain(kind) != resource_detail::domain(kind_)) {
            return;
        }
        const std::lock_guard lock(state_->mutex);
        state_->account(kind_, bytes_, false);
        state_->account(kind, bytes_, true);
        kind_ = kind;
    }

    void reset() {
        auto state = std::move(state_);
        if (!state) return;
        {
            const std::lock_guard lock(state->mutex);
            state->release(kind_, bytes_);
        }
        state->changed.notify_all();
    }

private:
    friend class ResourceManager;
    ResourceReservation(std::shared_ptr<resource_detail::State> state, ResourceKind kind, std::size_t bytes)
        : state_(std::move(state)), kind_(kind), bytes_(bytes) {}

    std::shared_ptr<resource_detail::State> state_;
    ResourceKind kind_{};
    std::size_t bytes_{};
};

class ResourceManager {
public:
    explicit ResourceManager(ResourceBudgets budget = {})
        : state_(std::make_shared<resource_detail::State>(budget)) {}

    [[nodiscard]] std::optional<ResourceReservation> tryReserve(
        ResourceKind kind, std::size_t bytes, Priority priority = currentJobPriority()) const {
        const std::lock_guard lock(state_->mutex);
        if (kind >= ResourceKind::count || !state_->fits(kind, bytes) ||
            state_->higherPriorityWaiting(kind, priority) ||
            !state_->leavesEssentialHeadroom(kind, bytes, priority)) {
            ++state_->snapshot.rejected;
            if (kind < ResourceKind::count && state_->fits(kind, bytes, true)) ++state_->snapshot.evictionRequests;
            return std::nullopt;
        }
        return acquire(kind, bytes);
    }

    [[nodiscard]] std::optional<ResourceReservation> reserve(
        ResourceKind kind, std::size_t bytes, std::stop_token stop, Priority priority = currentJobPriority(),
        std::chrono::steady_clock::duration timeout = std::chrono::steady_clock::duration::max()) const {
        std::unique_lock lock(state_->mutex);
        if (kind >= ResourceKind::count || !state_->fits(kind, bytes, true) ||
            !state_->leavesEssentialHeadroom(kind, bytes, priority, true)) {
            ++state_->snapshot.rejected;
            return std::nullopt;
        }
        const auto ready = [&] {
            return state_->fits(kind, bytes) && !state_->higherPriorityWaiting(kind, priority) &&
                state_->leavesEssentialHeadroom(kind, bytes, priority);
        };
        if (!ready() && !stop.stop_requested()) {
            auto& waiting = state_->waiting[static_cast<std::size_t>(resource_detail::domain(kind))]
                                           [static_cast<std::size_t>(priority)];
            ++waiting;
            ++state_->snapshot.pending;
            state_->snapshot.peakPending = std::max(state_->snapshot.peakPending, state_->snapshot.pending);
            ++state_->snapshot.evictionRequests;
            if (timeout == std::chrono::steady_clock::duration::max()) state_->changed.wait(lock, stop, ready);
            else state_->changed.wait_for(lock, stop, timeout, ready);
            --waiting;
            --state_->snapshot.pending;
            state_->changed.notify_all();
            state_->wakeSchedulerIfUnpressured();
        }
        if (stop.stop_requested()) {
            ++state_->snapshot.cancelled;
            return std::nullopt;
        }
        if (!ready()) {
            ++state_->snapshot.rejected;
            return std::nullopt;
        }
        return acquire(kind, bytes);
    }

    [[nodiscard]] bool waitForRelease(std::uint64_t sequence, std::stop_token stop,
                                      std::chrono::steady_clock::duration timeout) const {
        std::unique_lock lock(state_->mutex);
        return state_->changed.wait_for(lock, stop, timeout, [&] {
            return state_->snapshot.releaseSequence != sequence;
        });
    }

    void recordEvictions(std::size_t entries) const {
        const std::lock_guard lock(state_->mutex);
        state_->snapshot.evictions += entries;
    }

    void observeQueuedResults(std::size_t count) const {
        const std::lock_guard lock(state_->mutex);
        auto& stats = state_->snapshot;
        stats.queuedResults = count;
        stats.peakQueuedResults = std::max(stats.peakQueuedResults, count);
    }

    void observeDiskCache(std::uintmax_t bytes) const {
        const std::lock_guard lock(state_->mutex);
        auto& stats = state_->snapshot;
        stats.observedDiskBytes = bytes;
        stats.peakObservedDiskBytes = std::max(stats.peakObservedDiskBytes, bytes);
    }

    [[nodiscard]] ResourceSnapshot snapshot() const {
        const std::lock_guard lock(state_->mutex);
        return state_->snapshot;
    }

private:
    friend class Scheduler;

    [[nodiscard]] ResourceReservation acquire(ResourceKind kind, std::size_t bytes) const {
        state_->account(kind, bytes, true);
        return ResourceReservation(state_, kind, bytes);
    }

    std::shared_ptr<resource_detail::State> state_;
};

} // namespace chart
