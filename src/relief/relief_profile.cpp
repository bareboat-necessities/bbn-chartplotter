/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "relief/relief_profile.hpp"

#include <iomanip>
#include <sstream>

namespace chart::relief_profile {
namespace {

constexpr std::size_t stages = static_cast<std::size_t>(Stage::count);
constexpr std::size_t counters = static_cast<std::size_t>(Counter::count);
constexpr std::size_t gauges = static_cast<std::size_t>(Gauge::count);

std::array<std::atomic<std::int64_t>, stages> nanoseconds{};
std::array<std::atomic<std::uint64_t>, stages> calls{};
std::array<std::atomic<std::uint64_t>, counters> values{};
std::array<std::atomic<std::int64_t>, gauges> levels{};
std::array<std::atomic<std::int64_t>, gauges> peaks{};

constexpr std::array<const char*, stages> stageNames{
    "enc_prepare", "enc_read", "enc_geometry", "enc_observations", "enc_depth_grid", "enc_cache_read",
    "mesh_prepare", "mesh_cache_read", "mesh_select", "mesh_coast", "mesh_sample", "mesh_netcdf",
    "mesh_datum", "mesh_partition", "mesh_controls", "mesh_shorelines", "mesh_finish", "mesh_cache_write",
    "mesh_stitch", "viewport_update", "datum_fetch"};

constexpr std::array<const char*, counters> counterNames{
    "enc_prepared", "enc_cache_hits", "meshes_built", "mesh_cache_hits", "meshes_published",
    "meshes_discarded", "raster_samples", "controls_considered", "controls_inserted", "shoreline_segments",
    "partitioned_cells", "datum_normalized", "datum_identity", "datum_unavailable", "source_scans",
    "viewport_updates", "vdatum_requests", "vdatum_disk_hits", "vdatum_requests_avoided",
    "triangles_built", "offshore_triangles_saved", "coverage_warps"};

constexpr std::array<const char*, gauges> gaugeNames{"mesh_mib", "observation_mib"};

} // namespace

void add(Stage stage, std::chrono::steady_clock::duration elapsed) noexcept {
    const auto index = static_cast<std::size_t>(stage);
    nanoseconds[index].fetch_add(std::chrono::duration_cast<std::chrono::nanoseconds>(elapsed).count(),
                                 std::memory_order_relaxed);
    calls[index].fetch_add(1, std::memory_order_relaxed);
}

void count(Counter counter, std::uint64_t amount) noexcept {
    values[static_cast<std::size_t>(counter)].fetch_add(amount, std::memory_order_relaxed);
}

void adjust(Gauge gauge, std::int64_t delta) noexcept {
    const auto index = static_cast<std::size_t>(gauge);
    const auto level = levels[index].fetch_add(delta, std::memory_order_relaxed) + delta;
    auto peak = peaks[index].load(std::memory_order_relaxed);
    while (level > peak && !peaks[index].compare_exchange_weak(peak, level, std::memory_order_relaxed)) {}
}

Snapshot snapshot() noexcept {
    Snapshot result;
    for (std::size_t i = 0; i < stages; ++i) {
        result.seconds[i] = static_cast<double>(nanoseconds[i].load(std::memory_order_relaxed)) * 1e-9;
        result.calls[i] = calls[i].load(std::memory_order_relaxed);
    }
    for (std::size_t i = 0; i < counters; ++i) result.counters[i] = values[i].load(std::memory_order_relaxed);
    for (std::size_t i = 0; i < gauges; ++i) {
        result.current[i] = levels[i].load(std::memory_order_relaxed);
        result.peak[i] = peaks[i].load(std::memory_order_relaxed);
    }
    return result;
}

void reset() noexcept {
    for (auto& value : nanoseconds) value.store(0, std::memory_order_relaxed);
    for (auto& value : calls) value.store(0, std::memory_order_relaxed);
    for (auto& value : values) value.store(0, std::memory_order_relaxed);
    // Memory still held stays counted; only its peak restarts.
    for (std::size_t i = 0; i < gauges; ++i) peaks[i].store(levels[i].load(std::memory_order_relaxed));
}

std::string report(const Snapshot& snapshot) {
    std::ostringstream text;
    text << std::fixed << std::setprecision(3) << "Relief profile (elapsed seconds summed over calls, including nested stages):";
    for (std::size_t i = 0; i < stages; ++i) {
        if (snapshot.calls[i] == 0) continue;
        text << ' ' << stageNames[i] << '=' << snapshot.seconds[i] << "s/" << snapshot.calls[i];
    }
    text << "\nRelief counters:";
    for (std::size_t i = 0; i < counters; ++i) text << ' ' << counterNames[i] << '=' << snapshot.counters[i];
    text << "\nRelief memory:";
    for (std::size_t i = 0; i < gauges; ++i) {
        text << ' ' << gaugeNames[i] << '=' << static_cast<double>(snapshot.current[i]) / (1 << 20)
             << " peak_" << gaugeNames[i] << '=' << static_cast<double>(snapshot.peak[i]) / (1 << 20);
    }
    return text.str();
}

} // namespace chart::relief_profile
