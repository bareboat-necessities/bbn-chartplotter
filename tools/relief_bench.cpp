/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

// Offline relief benchmark. Reads ENC cells and elevation rasters already in
// a cache directory, prepares the relief for one camera and reports timings,
// counters and memory. It never downloads: run the chartplotter once with
// --prepare-only for the same area to fill the cache first.
//
//   relief-bench --cache-dir DIR --area W,S,E,N [--rotation DEG] [--tilt DEG]
//                [--size WxH] [--jobs N] [--progressive] [--pans N] [--idle-updates N]
//                [--registry-area W,S,E,N]
//
// --registry-area registers the ENC cells of a wider area than the camera
// frames, as after a long cruise, to show what a large source registry
// costs an unchanged view.

#include "charts/charts.hpp"
#include "noaa/noaa_catalog.hpp"
#include "core/navigation.hpp"
#include "relief/relief_loader.hpp"
#include "relief/relief_profile.hpp"
#include "scheduler/worker_pool.hpp"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <iomanip>
#include <iostream>
#include <mutex>
#include <numeric>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

#include <sys/resource.h>

namespace {

using Clock = std::chrono::steady_clock;

double seconds(Clock::duration duration) { return std::chrono::duration<double>(duration).count(); }

struct Options {
    chart::ChartSources sources;
    double rotation{};
    double tilt{72};
    chart::Point size{1280, 800};
    unsigned jobs{chart::defaultWorkerCount()};
    bool progressive{};
    int pans{};
    int idleUpdates{200};
    std::optional<chart::NoaaArea> registryArea;
};

Options parse(int argc, char** argv) {
    Options options;
    options.sources.offline = true;
    options.sources.prefetchNm = 0;
    for (int i = 1; i < argc; ++i) {
        const std::string argument = argv[i];
        const auto next = [&]() -> std::string {
            if (i + 1 == argc) throw std::invalid_argument(argument + " requires a value");
            return argv[++i];
        };
        if (argument == "--cache-dir") options.sources.cacheDirectory = next();
        else if (argument == "--area") options.sources.area = chart::parseNoaaArea(next());
        else if (argument == "--rotation") options.rotation = std::stod(next());
        else if (argument == "--tilt") options.tilt = std::stod(next());
        else if (argument == "--jobs") options.jobs = static_cast<unsigned>(std::stoul(next()));
        else if (argument == "--progressive") options.progressive = true;
        else if (argument == "--pans") options.pans = std::stoi(next());
        else if (argument == "--idle-updates") options.idleUpdates = std::stoi(next());
        else if (argument == "--registry-area") options.registryArea = chart::parseNoaaArea(next());
        else if (argument == "--size") {
            const auto value = next();
            const auto x = value.find('x');
            if (x == std::string::npos) throw std::invalid_argument("--size requires WIDTHxHEIGHT");
            options.size = {std::stod(value.substr(0, x)), std::stod(value.substr(x + 1))};
        } else {
            throw std::invalid_argument("Unknown argument " + argument);
        }
    }
    if (options.sources.cacheDirectory.empty() || !options.sources.area) {
        throw std::invalid_argument("--cache-dir and --area are required");
    }
    return options;
}

double percentile(std::vector<double> values, double fraction) {
    if (values.empty()) return 0;
    std::ranges::sort(values);
    const auto rank = static_cast<std::size_t>(std::max(1.0, std::ceil(fraction * values.size()))) - 1;
    return values[std::min(rank, values.size() - 1)];
}

class Waiter {
public:
    void wake() {
        const std::lock_guard lock(mutex_);
        woken_ = true;
        changed_.notify_all();
    }
    void wait() {
        std::unique_lock lock(mutex_);
        changed_.wait_for(lock, std::chrono::milliseconds(50), [&] { return woken_; });
        woken_ = false;
    }

private:
    std::mutex mutex_;
    std::condition_variable changed_;
    bool woken_{};
};

struct Progress {
    double firstMesh{-1};
    double complete{-1}; // Every visible tile shows a mesh.
    double ready{-1};    // Every visible tile shows the mesh of its final inputs.
    std::size_t tiles{};
};

Progress settle(chart::ReliefLoader& relief, Waiter& waiter, Clock::time_point start) {
    Progress progress;
    while (progress.ready < 0) {
        waiter.wait();
        auto update = relief.take();
        if (!update) continue;
        const auto now = seconds(Clock::now() - start);
        if (!update->meshes.empty() && progress.firstMesh < 0) progress.firstMesh = now;
        if (!update->visible.empty() && update->meshes.size() == update->visible.size() && progress.complete < 0) {
            progress.complete = now;
        }
        if (update->ready) {
            progress.ready = now;
            progress.tiles = update->meshes.size();
            if (progress.complete < 0) progress.complete = now;
        }
    }
    return progress;
}

void printProgress(const char* name, const Progress& progress) {
    std::cout << name << ": first_mesh_s=" << progress.firstMesh << " all_tiles_shown_s=" << progress.complete
              << " ready_s=" << progress.ready << " tiles=" << progress.tiles << '\n';
}

} // namespace

int main(int argc, char** argv) {
    try {
        const auto options = parse(argc, argv);
        std::cout << std::fixed << std::setprecision(4);
        chart::WorkerPool pool(options.jobs);

        const auto scanStart = Clock::now();
        chart::EncReliefSources sources;
        std::vector<chart::Bounds> bounds;
        auto registry = options.sources;
        if (options.registryArea) registry.area = options.registryArea;
        chart::streamCharts(registry, [&](chart::Chart entry) {
            bounds.push_back(entry.bounds);
            sources.add(entry);
        }, {}, {}, &pool);
        std::cout << "Chart scan: " << sources.cells().size() << " ENC relief source(s) in "
                  << seconds(Clock::now() - scanStart) << " s\n";

        chart::Navigation navigation;
        const auto& area = *options.sources.area;
        auto lower = chart::mercator(area.west, area.south);
        auto upper = chart::mercator(area.east, area.north);
        if (upper.x < lower.x) upper.x += chart::worldWidth;
        navigation.fit({lower.x, lower.y, upper.x, upper.y}, options.size, 0.88, options.rotation, options.tilt);

        Waiter waiter;
        chart::relief_profile::reset();
        const auto start = Clock::now();
        chart::ReliefLoader relief(pool, options.sources.cacheDirectory, true, !options.progressive, 0,
                                   [&] { waiter.wake(); });
        relief.requestViewport(navigation.view(), options.size, chart::Activity::idle, true, sources);
        const auto initial = settle(relief, waiter, start);
        printProgress("Initial view", initial);
        std::cout << chart::relief_profile::report(chart::relief_profile::snapshot()) << '\n';

        // An unchanged view with the whole ENC registry: the cost every frame pays.
        std::vector<double> idle;
        for (int i = 0; i < options.idleUpdates; ++i) {
            const auto before = Clock::now();
            relief.requestViewport(navigation.view(), options.size, chart::Activity::idle, true, sources);
            idle.push_back(seconds(Clock::now() - before) * 1e3);
        }
        if (!idle.empty()) {
            // The first and last quarters show whether repeated updates slow down.
            const auto quarter = std::max<std::size_t>(1, idle.size() / 4);
            const auto mean = [](auto first, auto last) {
                return std::accumulate(first, last, 0.0) / static_cast<double>(std::distance(first, last));
            };
            std::cout << "Unchanged view update: p50_ms=" << percentile(idle, 0.5)
                      << " p95_ms=" << percentile(idle, 0.95) << " max_ms=" << percentile(idle, 1.0)
                      << " first_quarter_mean_ms=" << mean(idle.begin(), idle.begin() + quarter)
                      << " last_quarter_mean_ms=" << mean(idle.end() - quarter, idle.end()) << '\n';
        }

        std::vector<double> panUpdate, panReady;
        for (int i = 0; i < options.pans; ++i) {
            navigation.pan({options.size.x * 0.15, options.size.y * 0.05});
            const auto before = Clock::now();
            relief.requestViewport(navigation.view(), options.size, chart::Activity::idle, true, sources);
            panUpdate.push_back(seconds(Clock::now() - before) * 1e3);
            // A short pan can keep the same tiles, and then nothing new is
            // published: wait on the loader's own readiness instead.
            relief.wait();
            panReady.push_back(seconds(Clock::now() - before) * 1e3);
            while (relief.take()) {}
        }
        if (!panUpdate.empty()) {
            std::cout << "Pan: count=" << panUpdate.size() << " update_p95_ms=" << percentile(panUpdate, 0.95)
                      << " update_max_ms=" << percentile(panUpdate, 1.0)
                      << " ready_p50_ms=" << percentile(panReady, 0.5) << " ready_p95_ms="
                      << percentile(panReady, 0.95) << " ready_max_ms=" << percentile(panReady, 1.0) << '\n';
            std::cout << chart::relief_profile::report(chart::relief_profile::snapshot()) << '\n';
        }
        relief.cancel();
        rusage usage{};
        getrusage(RUSAGE_SELF, &usage);
        std::cout << "Peak RSS: " << static_cast<double>(usage.ru_maxrss) / 1024.0 << " MiB\n";
    } catch (const std::exception& error) {
        std::cerr << "relief-bench: " << error.what() << '\n';
        return 1;
    }
}
