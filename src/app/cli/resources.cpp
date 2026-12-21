/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "app/cli/commands.hpp"
#include "hydro/hydro.hpp"
#include "ui/language.hpp"
#include "app/background_loader.hpp"
#include "app/viewer.hpp"
#include "charts/basemap_mesh.hpp"
#include "charts/basemap_sources.hpp"
#include "charts/cache.hpp"
#include "cache/preparation_profile.hpp"
#include "charts/cached_preparation.hpp"
#include "charts/cache_pruning.hpp"
#include "charts/charts.hpp"
#ifdef BBN_HAS_FEATURE_DATABASE
#include "charts/feature_store.hpp"
#endif
#include "core/navigation.hpp"
#include "enc/catalogue.hpp"
#include "downloader/osea_catalog.hpp"
#include "noaa/noaa_raster.hpp"
#include "portrayal/portrayal_dates.hpp"
#include "raster/brazil_chart_import.hpp"
#include "raster/brazil_chart_inputs.hpp"
#include "relief/relief_cache.hpp"
#include "relief/relief_loader.hpp"
#include "relief/world_relief.hpp"
#include "render/renderer.hpp"
#include "scheduler/worker_pool.hpp"
#include "scheduler/resource_manager.hpp"
#include "terrain/terrain_canvas.hpp"
#include "terrain/terrain_store.hpp"
#include "ui/viewer_layers.hpp"
#include "platform/files.hpp"
#ifdef _WIN32
#include <SDL.h>
#endif

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <ctime>
#include <mutex>
#include <thread>
#include <exception>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iomanip>
#include <iostream>
#include <iterator>
#include <limits>
#include <memory>
#include <numbers>
#include <optional>
#include <span>
#include <sstream>
#include <stdexcept>
#include <string_view>
#include <syncstream>
#include <utility>
#include <vector>

namespace {
std::optional<std::size_t> processResidentKiB() {
    std::ifstream status("/proc/self/status");
    for (std::string line; std::getline(status, line);) {
        if (!line.starts_with("VmRSS:")) continue;
        std::istringstream quantity(line.substr(6));
        std::size_t kib{};
        if (quantity >> kib) return kib;
    }
    return {};
}

} // namespace

namespace chart::app::cli {
std::size_t sharedPhysicalBudget() {
#if defined(__aarch64__) || defined(__arm__)
    const auto pages = ::sysconf(_SC_PHYS_PAGES);
    const auto size = ::sysconf(_SC_PAGESIZE);
    if (pages > 0 && size > 0) {
        return static_cast<std::size_t>(std::min<std::uint64_t>(
            static_cast<std::uint64_t>(pages) * size / 2, std::numeric_limits<std::size_t>::max()));
    }
#endif
    return 0;
}
} // namespace chart::app::cli

void chart::app::reportResources(const chart::ResourceManager& resources, const chart::WorkerPool& preparation) {
    const auto managed = resources.snapshot();
    const auto queued = preparation.snapshot();
    std::clog << "Managed estimates, current/peak KiB CPU " << managed.cpuBytes / 1024 << '/'
              << managed.peakCpuBytes / 1024 << ", preparation " << managed.temporaryBytes / 1024 << '/'
              << managed.peakTemporaryBytes / 1024 << ", Vulkan " << managed.gpuBytes / 1024 << '/'
              << managed.peakGpuBytes / 1024;
    if (managed.budget.sharedBytes) std::clog << " | shared limit " << managed.budget.sharedBytes / 1024 << " KiB";
    if (const auto rss = processResidentKiB()) std::clog << " | process RSS " << *rss << " KiB";
    std::clog << " | cache " << managed.observedDiskBytes / 1024 << '/' << managed.peakObservedDiskBytes / 1024
              << " KiB disk current/peak\n";
    std::clog << "Reservations " << managed.pending << " pending, " << managed.rejected << " rejected, "
              << managed.cancelled << " cancelled | eviction " << managed.evictions << " completed, "
              << managed.evictionRequests << " requests\n";
    std::clog << "Preparation " << queued.running << " running, " << queued.waitingForCapacity
              << " waiting for capacity, " << queued.concurrency << '/' << queued.upperConcurrency
              << " worker limit | queued";
    for (const auto count : queued.queued) std::clog << ' ' << count;
    std::clog << " (highest priority first) | window results " << managed.queuedResults << '/'
              << managed.peakQueuedResults << " current/peak\n";
    const std::chrono::duration<double> jobSeconds = queued.finishedJobTime;
    std::clog << "Preparation utilization | " << queued.peakRunning << '/' << queued.upperConcurrency
              << " peak/total workers, " << queued.upperConcurrency - queued.running << " idle now"
              << " | " << queued.finished << '/' << queued.finished + queued.running << " finished/started jobs"
              << " | " << jobSeconds.count() << " s summed elapsed in finished jobs"
              << " | " << managed.peakPending << " peak pending reservations\n";
    for (std::size_t i = 0; i < chart::resourceKindCount; ++i) {
        if (managed.peakBytes[i] == 0) continue;
        std::clog << "  " << chart::resourceKindNames[i] << ' ' << managed.bytes[i] / 1024 << '/'
                  << managed.peakBytes[i] / 1024 << " KiB\n";
    }
}
