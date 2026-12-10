/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include <algorithm>
#include <array>
#include <condition_variable>
#include <cstddef>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <stop_token>
#include <utility>

namespace chart {

enum class ResourceKind {
    decodedChart, decodedFeatures, atlas, featureIndex, download, decompression, preparation,
    completedResult, relief, elevation, datum, gpuGeometry, gpuTexture, gpuStaging, gpuOther, disk, count
};

struct ResourceBudgets {
    std::size_t cpuBytes{512ULL << 20};
    std::size_t temporaryBytes{192ULL << 20};
    std::size_t gpuBytes{256ULL << 20};
    std::size_t diskBytes{std::numeric_limits<std::size_t>::digits > 32 ? 16ULL << 30 : 2ULL << 30};
};

struct ResourceSnapshot {
    ResourceBudgets budget;
    std::array<std::size_t, static_cast<std::size_t>(ResourceKind::count)> bytes{};
    std::size_t cpuBytes{};
    std::size_t temporaryBytes{};
    std::size_t gpuBytes{};
    std::size_t diskBytes{};
    std::size_t rejected{};
};

namespace resource_detail {

enum class Domain { cpu, temporary, gpu, disk };

constexpr Domain domain(ResourceKind kind) {
    switch (kind) {
    case ResourceKind::download:
    case ResourceKind::decompression:
    case ResourceKind::preparation:
    case ResourceKind::completedResult:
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
    explicit State(ResourceBudgets budget) : snapshot{budget} {}

    [[nodiscard]] bool fits(ResourceKind kind, std::size_t bytes, bool totalOnly = false) const {
        const auto enough = [&](std::size_t capacity, std::size_t used) {
            return bytes <= capacity - (totalOnly ? 0 : used);
        };
        switch (domain(kind)) {
        case Domain::cpu: {
            // Persistent allocations leave headroom for preparation. Otherwise
            // workers can wait for a charge the coordinator cannot release
            // until those same workers return a result.
            const auto temporary = std::min(snapshot.budget.cpuBytes, snapshot.budget.temporaryBytes);
            return enough(snapshot.budget.cpuBytes - temporary, snapshot.cpuBytes - snapshot.temporaryBytes);
        }
        case Domain::temporary: return enough(snapshot.budget.cpuBytes, snapshot.cpuBytes) &&
            enough(snapshot.budget.temporaryBytes, snapshot.temporaryBytes);
        case Domain::gpu: return enough(snapshot.budget.gpuBytes, snapshot.gpuBytes);
        case Domain::disk: return enough(snapshot.budget.diskBytes, snapshot.diskBytes);
        }
        return false;
    }

    void account(ResourceKind kind, std::size_t bytes, bool add) {
        const auto update = [&](std::size_t& value) {
            if (add) value += bytes;
            else value -= bytes;
        };
        update(snapshot.bytes[static_cast<std::size_t>(kind)]);
        switch (domain(kind)) {
        case Domain::temporary:
            update(snapshot.temporaryBytes);
            [[fallthrough]];
        case Domain::cpu: update(snapshot.cpuBytes); break;
        case Domain::gpu: update(snapshot.gpuBytes); break;
        case Domain::disk: update(snapshot.diskBytes); break;
        }
    }

    std::mutex mutex;
    std::condition_variable_any changed;
    ResourceSnapshot snapshot;
};

} // namespace resource_detail

class ResourceManager;

// Own one accounting charge. Move the charge with the allocation or queued
// result, and release it only when the allocation or GPU fence is retired.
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

    void reset() {
        auto state = std::move(state_);
        if (!state) return;
        {
            const std::lock_guard lock(state->mutex);
            state->account(kind_, bytes_, false);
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

    [[nodiscard]] std::optional<ResourceReservation> tryReserve(ResourceKind kind, std::size_t bytes) const {
        const std::lock_guard lock(state_->mutex);
        if (kind >= ResourceKind::count || !state_->fits(kind, bytes)) {
            ++state_->snapshot.rejected;
            return std::nullopt;
        }
        return acquire(kind, bytes);
    }

    [[nodiscard]] std::optional<ResourceReservation> reserve(ResourceKind kind, std::size_t bytes,
                                                              std::stop_token stop) const {
        std::unique_lock lock(state_->mutex);
        if (kind >= ResourceKind::count || !state_->fits(kind, bytes, true)) {
            ++state_->snapshot.rejected;
            return std::nullopt;
        }
        if (!state_->changed.wait(lock, stop, [&] { return state_->fits(kind, bytes); }) ||
            stop.stop_requested()) return std::nullopt;
        return acquire(kind, bytes);
    }

    [[nodiscard]] ResourceSnapshot snapshot() const {
        const std::lock_guard lock(state_->mutex);
        return state_->snapshot;
    }

private:
    [[nodiscard]] ResourceReservation acquire(ResourceKind kind, std::size_t bytes) const {
        state_->account(kind, bytes, true);
        return ResourceReservation(state_, kind, bytes);
    }

    std::shared_ptr<resource_detail::State> state_;
};

} // namespace chart
