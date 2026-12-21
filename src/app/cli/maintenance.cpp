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

namespace chart::app::cli {

void reportPruned(const chart::CachePruneResult& pruned) {
    std::ostringstream message;
    message << "Pruned " << pruned.entries << " unused cache entr" << (pruned.entries == 1 ? "y" : "ies") << " ("
            << std::fixed << std::setprecision(1) << static_cast<double>(pruned.bytes) / (1024.0 * 1024.0)
            << " MiB)\n";
    std::clog << message.str();
}

void pruneDaily(const std::filesystem::path& cacheDirectory) {
    try {
        if (const auto pruned = chart::pruneCacheOncePerDay(cacheDirectory); pruned && pruned->entries > 0) {
            reportPruned(*pruned);
        }
    } catch (const std::exception& error) {
        std::clog << "Cache pruning skipped: " << error.what() << '\n';
    }
}


} // namespace chart::app::cli
