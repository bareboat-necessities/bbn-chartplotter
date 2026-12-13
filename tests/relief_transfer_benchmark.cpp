/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "relief_fixtures.hpp"

#include "downloader/http_fetch.hpp"
#include "scheduler/worker_pool.hpp"
#include "util/gdal_registration.hpp"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <memory>
#include <mutex>
#include <optional>
#include <semaphore>
#include <stdexcept>
#include <stop_token>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace {

namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;

constexpr auto safetyTimeout = std::chrono::seconds(15);
constexpr chart::ReliefTile oldTile{10, 200, 378};
constexpr chart::ReliefTile targetTile{10, 310, 378};
constexpr chart::ReliefTile coarseParent{9, 155, 189};
constexpr chart::Point viewport{40, 20};

void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

struct WorkingDirectory {
    WorkingDirectory() {
        auto name = (fs::temp_directory_path() / "bbn-relief-transfer-XXXXXX").string();
        if (!mkdtemp(name.data())) throw std::runtime_error("Could not create the relief benchmark cache");
        path = std::move(name);
    }
    ~WorkingDirectory() {
        std::error_code ignored;
        fs::remove_all(path, ignored);
    }
    fs::path path;
};

// Both transfers block until the test explicitly changes their state. There
// is no wall-clock delay in the fixture and it never makes a network request.
class TransferGate {
public:
    explicit TransferGate(fs::path refinedRaster) : refinedRaster_(std::move(refinedRaster)) {}

    void fetch(std::string_view url, const fs::path& path, std::stop_token stop) {
        std::unique_lock lock(mutex_);
        if (!started_) {
            started_ = Clock::now();
            oldUrl_ = url;
            changed_.notify_all();
            changed_.wait(lock, stop, [] { return false; });
            cancelled_ = Clock::now();
            changed_.notify_all();
            throw chart::DownloadCanceled{};
        }
        if (!cancelled_ || url == oldUrl_ || requested_) {
            throw std::runtime_error("Unexpected terrain transfer after changing the viewport");
        }
        requested_ = Clock::now();
        changed_.notify_all();
        if (!changed_.wait(lock, stop, [&] { return released_.has_value(); })) {
            throw chart::DownloadCanceled{};
        }
        lock.unlock();
        fs::copy_file(refinedRaster_, path);
    }

    void waitForOldTransfer() {
        (void)waitFor(started_, "The initial viewport did not start a transfer");
    }

    Clock::time_point waitForCancellation() {
        return waitFor(cancelled_, "The old viewport transfer did not observe cancellation");
    }

    Clock::time_point waitForRefinedTransfer() {
        return waitFor(requested_, "The new viewport did not start a transfer");
    }

    Clock::time_point releaseRefinedTransfer() {
        const std::lock_guard lock(mutex_);
        released_ = Clock::now();
        changed_.notify_all();
        return *released_;
    }

private:
    Clock::time_point waitFor(const std::optional<Clock::time_point>& event, const char* error) {
        std::unique_lock lock(mutex_);
        require(changed_.wait_for(lock, safetyTimeout, [&] { return event.has_value(); }), error);
        return *event;
    }

    fs::path refinedRaster_;
    std::mutex mutex_;
    std::condition_variable_any changed_;
    std::string oldUrl_;
    std::optional<Clock::time_point> started_, cancelled_, requested_, released_;
};

chart::View viewFor(chart::ReliefTile tile) {
    const auto bounds = chart::reliefTileBounds(tile);
    return {bounds.center(), (bounds.east - bounds.west) / 512, 0, 70};
}

template<class Predicate>
Clock::time_point receiveMesh(chart::ReliefLoader& loader, std::counting_semaphore<1024>& available,
                             Predicate wanted, const char* error) {
    const auto deadline = Clock::now() + safetyTimeout;
    for (;;) {
        if (auto update = loader.take(); update) {
            const auto observed = Clock::now();
            require(std::ranges::all_of(update->meshes, [](const auto& entry) { return entry.first == targetTile; }),
                    "A consumed relief update contained a mesh outside the target viewport");
            if (update->visible.size() == 1 && update->visible.front() == targetTile &&
                std::ranges::any_of(update->meshes, [&](const auto& entry) {
                    return !entry.second->indices.empty() && wanted(*update, *entry.second);
                })) {
                return observed;
            }
        }
        require(available.try_acquire_until(deadline), error);
    }
}

struct Sample {
    double cancellationMs{};
    double requestMs{};
    double coarseMs{};
    double refinementMs{};
};

double milliseconds(Clock::duration elapsed) {
    return std::chrono::duration<double, std::milli>(elapsed).count();
}

Sample measure(const fs::path& scratch) {
    const auto cache = scratch / "cache";
    const auto raster = scratch / "refined.nc";
    relief_fixtures::writeReliefTile(cache, coarseParent, false, -1000);
    relief_fixtures::writeReliefTile(cache, targetTile, true, 1600, raster);

    TransferGate gate(raster);
    chart::WorkerPool preparation(2);
    std::counting_semaphore<1024> available{0};
    chart::ReliefLoader loader(preparation, cache, false, false, 0, [&] { available.release(); },
        {.fixed = std::make_shared<const chart::VerticalDatumModel>()},
        {.download = [&](auto url, const auto& destination, auto stop) { gate.fetch(url, destination, stop); },
         .providers = chart::parseReliefProviders("etopo")});

    loader.requestViewport(viewFor(oldTile), viewport, chart::Activity::idle, true);
    gate.waitForOldTransfer();
    const auto switched = Clock::now();
    require(loader.requestViewport(viewFor(targetTile), viewport, chart::Activity::idle, true),
            "The benchmark views did not select disjoint terrain");
    const auto coarse = receiveMesh(loader, available, [](const auto& update, const auto& mesh) {
        return !update.ready && mesh.maximumElevation < 0;
    }, "The new viewport did not provide cached coarse terrain before the exact raster arrived");
    const auto cancelled = gate.waitForCancellation();
    const auto requested = gate.waitForRefinedTransfer();

    const auto released = gate.releaseRefinedTransfer();
    const auto refined = receiveMesh(loader, available, [](const auto& update, const auto& mesh) {
        return update.ready && mesh.minimumElevation > 1000;
    }, "The new viewport did not replace the coarse terrain with the downloaded refinement");

    return {milliseconds(cancelled - switched), milliseconds(requested - switched), milliseconds(coarse - switched),
            milliseconds(refined - released)};
}

double median(const std::vector<Sample>& runs, double Sample::*metric) {
    std::vector<double> values;
    values.reserve(runs.size());
    for (const auto& run : runs) values.push_back(run.*metric);
    std::ranges::sort(values);
    const auto middle = values.size() / 2;
    return values.size() % 2 ? values[middle] : (values[middle - 1] + values[middle]) / 2;
}

int runCount(int argc, char** argv) {
    if (argc == 1) return 5;
    constexpr auto usage = "Usage: relief-transfer-benchmark [--runs COUNT]";
    require(argc == 3 && std::string_view(argv[1]) == "--runs", usage);
    const std::string_view text(argv[2]);
    int count{};
    const auto end = text.data() + text.size();
    const auto [parsed, error] = std::from_chars(text.data(), end, count);
    require(parsed == end && error == std::errc{} && count > 0, usage);
    return count;
}

} // namespace

int main(int argc, char** argv) {
    try {
        const int count = runCount(argc, argv);
        chart::registerGdalDrivers();
        std::vector<Sample> samples;
        std::cout << "Synthetic ETOPO transfers through the real relief loader. All times are wall-clock milliseconds.\n"
                  << "The first three measurements start at the viewport switch. The last starts at response release.\n"
                  << "run,old_transfer_cancelled,new_transfer_requested,coarse_mesh_observed,"
                     "refined_mesh_observed_after_release\n"
                  << std::fixed << std::setprecision(3);
        for (int run = 0; run < count; ++run) {
            const WorkingDirectory working;
            const auto sample = measure(working.path);
            samples.push_back(sample);
            std::cout << run + 1 << ',' << sample.cancellationMs << ',' << sample.requestMs << ',' << sample.coarseMs << ','
                      << sample.refinementMs << '\n';
        }
        std::cout << "median," << median(samples, &Sample::cancellationMs) << ','
                  << median(samples, &Sample::requestMs) << ',' << median(samples, &Sample::coarseMs) << ','
                  << median(samples, &Sample::refinementMs) << '\n';
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
