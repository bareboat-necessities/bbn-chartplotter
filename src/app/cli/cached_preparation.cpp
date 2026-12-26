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
#include <unordered_set>
#include <vector>

namespace chart::app::cli {

void sampleCachedEnc(std::stop_token stop, const chart::WorkerPool& pool) {
    using namespace chart::prep;
    std::mutex mutex;
    std::condition_variable_any wake;
    std::unique_lock lockGuard(mutex);
    const auto start = std::chrono::steady_clock::now();
#ifndef _WIN32
    const auto cpu = std::clock();
#endif
#ifdef __linux__
    const auto before = Session::written();
#endif
    while (!stop.stop_requested()) {
        wake.wait_for(lockGuard, stop, std::chrono::seconds(15), [] { return false; });
        if (stop.stop_requested()) break;
        const auto jobs = pool.snapshot();
        const std::chrono::duration<double> elapsed = std::chrono::steady_clock::now() - start;
        std::osyncstream line(std::clog);
        line << "ENC live | " << static_cast<unsigned>(elapsed.count()) << " s | workers "
             << jobs.running << '/' << jobs.upperConcurrency << " | writers " << active.load();
#ifndef _WIN32
        const auto now = std::clock();
        if (cpu != std::clock_t(-1) && now >= cpu)
            line << " | average CPU cores " << double(now - cpu) / CLOCKS_PER_SEC / elapsed.count();
#endif
#ifdef __linux__
        const auto bytes = Session::written();
        if (bytes >= before) line << " | written MiB " << (bytes - before) / (1 << 20);
#endif
        line << " | completed/running/summed-ms";
        for (auto* c : {&extract, &decode, &mesh, &fileSync, &directorySync, &groupSync, &commit,
                        &activate, &memory, &chart::prep::lock, &writerWait}) {
            line << " | " << c->name << ' ' << c->calls.load() << '/' << c->running.load()
                 << '/' << c->ns.load() / 1000000;
        }
        line << std::endl;
    }
}

void prepareCachedEnc(const Options& options, chart::WorkerPool& preparation, std::stop_token stop, const std::function<void(double)>& reportProgress) {
    chart::prep::Session profileSession(options.rendering.profile);
    const auto started = std::chrono::steady_clock::now();
#ifndef _WIN32
    const auto cpuStart = std::clock();
#endif
    auto sources = options.sources;
    std::clog << "Scanning cached ENC sources" << std::endl;
    const bool importedOnly = !options.cm93Directory.empty(); // Leave other local charts alone.
    auto cached = chart::discoverCachedEncSources(sources.cacheDirectory, sources.enableNoaa, sources.providers,
                                                 {}, stop, sources.resources.get(), !importedOnly);
    sources.providerCatalogue = std::move(cached.providerCatalogue);
    sources.allowBasicPortrayal = false;
    sources.meshRequest.verifyFrames = true;
    for (const auto& error : cached.errors) std::cerr << error << '\n';

    struct Archive {
        std::string id;
        std::uintmax_t bytes;
        const chart::OseaSlice* slice{};
    };
    // An immutable OSEA package can span several geographical regions.
    // Select logical chart identities without editing its verified catalogue.
    std::unordered_set<std::string> requested;
    if (!options.prepareCellList.empty()) {
        std::ifstream input(options.prepareCellList);
        if (!input) throw std::runtime_error("Cannot open --prepare-cell-list");
        std::string id;
        while (std::getline(input, id)) {
            if (id.ends_with('\r')) id.pop_back();
            if (!cached.archives.contains(id)) throw std::runtime_error("Missing cached ENC cell: " + id);
            if (!requested.insert(id).second) throw std::runtime_error("Duplicate ENC cell: " + id);
        }
        if (requested.empty() || !input.eof()) throw std::runtime_error("Invalid or empty --prepare-cell-list");
    }
    std::vector<Archive> archiveSizes;
    archiveSizes.reserve(cached.archives.size());
    for (const auto& [id, archive] : cached.archives) {
        if (!requested.empty() && !requested.contains(id)) continue;
        std::error_code error;
        // OSEA slices have known sizes and offsets within immutable packs.
        if (sources.providerCatalogue) {
            const auto row = sources.providerCatalogue->find(id);
            if (row != sources.providerCatalogue->end() && row->second.osea) {
                archiveSizes.push_back({id, row->second.osea->length, row->second.osea.get()});
                continue;
            }
        }
        const auto bytes = std::filesystem::file_size(archive, error);
        archiveSizes.push_back({id, error ? 0 : bytes});
    }
    // Read neighbouring OSEA slices together for sequential pack I/O and
    // locality in the feature R-tree. Start large packs and outliers early.
    std::ranges::stable_sort(archiveSizes, [](const Archive& a, const Archive& b) {
        if (std::max(a.bytes, b.bytes) >= (1U << 20)) return a.bytes > b.bytes;
        const auto rank = [](const Archive& entry) {
            return entry.slice ? entry.slice->pack->bytes : entry.bytes;
        };
        if (rank(a) != rank(b)) return rank(a) > rank(b);
        if (!a.slice || !b.slice) return a.slice && !b.slice;
        if (a.slice->pack->id != b.slice->pack->id) return a.slice->pack->id < b.slice->pack->id;
        return a.slice->offset < b.slice->offset;
    });
    std::vector<std::string> cells;
    cells.reserve(archiveSizes.size());
    for (auto& archive : archiveSizes) cells.push_back(std::move(archive.id));
#ifdef BBN_HAS_FEATURE_DATABASE
    // With only retired generations left, warmCached never opens a writer.
    // Check the schema and binding without opening a writer.
    if (cells.empty() && cached.errors.empty()) {
        const auto database = sources.featureDatabase.empty() ? sources.cacheDirectory / "features.sqlite"
                                                               : sources.featureDatabase;
        const auto inventory = sources.cacheDirectory / "chart-inventory.sqlite";
        if (std::filesystem::is_regular_file(database) && std::filesystem::is_regular_file(inventory)) {
            const chart::FeatureStore index(database, chart::FeatureStore::Mode::readOnly,
                {.resources = sources.resources, .inventory = inventory});
        }
    }
#endif
    if (!cells.empty()) {
        std::clog << "Checking " << cells.size() << " cached ENC cell(s) with up to "
                  << preparation.size() << " workers\n";
    }

    chart::ChartLoader loader(preparation, chart::ChartLoader::Purpose::preparation);
    std::size_t completed = 0;
    std::size_t ready = 0;
    std::vector<std::string> deferred;
    const auto progress = [&](const std::string& cell, std::string_view status, std::string_view detail = {}) {
        std::osyncstream line(std::clog);
        line << '[' << ++completed << '/' << cells.size() << "] " << cell << ' ' << status;
        if (reportProgress && !cells.empty()) reportProgress(double(completed)/cells.size());
        if (!detail.empty()) line << " (" << detail << ')';
        line << std::endl;
    };
    const auto report = [&](const std::string& cell, std::exception_ptr error, bool retry) {
        if (!error) {
            ++ready;
            progress(cell, "ready");
            return;
        }
        try {
            std::rethrow_exception(error);
        } catch (const chart::ResourcePressure& failure) {
            if (retry) {
                deferred.push_back(cell);
                std::osyncstream(std::clog) << cell << " queued for a retry after parallel preparation ("
                                            << failure.what() << ')' << std::endl;
            } else {
                progress(cell, "failed", failure.what());
            }
        } catch (const std::exception& failure) {
            progress(cell, "failed", failure.what());
        }
    };
    std::jthread sampler;
    if (options.rendering.profile && !cells.empty())
        sampler = std::jthread(sampleCachedEnc, std::cref(preparation));
    const auto parallelStart = std::chrono::steady_clock::now();
    loader.warmCached(sources, {}, cells, [&](const auto& cell, auto error) { report(cell, error, true); },
                      stop, chart::Priority::visibleChart);
    const auto retryStart = std::chrono::steady_clock::now();
    // Retry memory-limited cells individually after the parallel jobs have finished.
    for (const auto& cell : deferred) {
        if(stop.stop_requested()) break;
        loader.warmCached(sources, {}, std::span(&cell, 1),
            [&](const auto& id, auto error) { report(id, error, false); }, stop, chart::Priority::visibleChart);
    }
    const std::chrono::duration<double> elapsed = std::chrono::steady_clock::now() - started;
    if (options.rendering.profile) {
        const std::chrono::duration<double> scan = parallelStart - started;
        const std::chrono::duration<double> parallel = retryStart - parallelStart;
        std::clog << "Cached ENC profile | scan " << scan.count() << " s | parallel " << parallel.count()
                  << " s | " << deferred.size() << " serial retries in " << (elapsed - scan - parallel).count() << " s";
#ifndef _WIN32
        // Windows clock() measures wall time. POSIX reports CPU time across threads.
        const auto cpuEnd = std::clock();
        if (cpuStart != std::clock_t(-1) && cpuEnd >= cpuStart && elapsed.count() > 0) {
            std::clog << " | average CPU cores " << (double(cpuEnd) - cpuStart) / CLOCKS_PER_SEC / elapsed.count();
        }
#endif
        std::clog << '\n';
    }
    std::cout << "Cached ENC meshes ready: " << ready << '/' << cells.size() << " (" << elapsed.count() << " s)\n";
    if (ready != cells.size() || !cached.errors.empty()) {
        throw std::runtime_error("Some cached ENC sources could not be prepared");
    }
}

} // namespace chart::app::cli
