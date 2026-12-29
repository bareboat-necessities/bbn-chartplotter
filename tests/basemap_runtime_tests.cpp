/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "charts/basemap_mesh.hpp"
#include "charts/basemap_runtime.hpp"
#include "charts/pack_context.hpp"
#include "core/navigation.hpp"
#include "scheduler/resource_manager.hpp"
#include "scheduler/worker_pool.hpp"
#include "util/gdal_registration.hpp"

#include <gdal_priv.h>
#include <ogrsf_frmts.h>

#include <atomic>
#include <chrono>
#include <future>
#include <iostream>
#include <optional>
#include <stdexcept>
#include <thread>

#include <unistd.h>

namespace {

using namespace chart;
using TestClock = std::chrono::steady_clock;
using namespace std::chrono_literals;
namespace fs = std::filesystem;

void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

void checkScale() {
    using enum BasemapResolution;
    require(basemapResolutionForScale(0) == low && basemapResolutionForScale(-1, full) == low,
            "Invalid scale should select the lowest supported level");
    require(basemapResolutionForScale(50'000'001) == low, "Wider scales should use Low");
    require(basemapResolutionForScale(50'000'000) == medium, "Medium boundary should be inclusive");
    require(basemapResolutionForScale(2'000'000) == high, "High boundary should be inclusive");
    require(basemapResolutionForScale(300'000) == high, "High boundary should be inclusive");
    require(basemapResolutionForScale(100'000) == full, "Full boundary should be inclusive");
    require(basemapResolutionForScale(100'000, high) == high, "High should survive near-scale oscillation");
    require(basemapResolutionForScale(84'999, high) == full, "Zooming in should promote after the band");
    require(basemapResolutionForScale(114'999, full) == full, "Full should survive near-scale oscillation");
    require(basemapResolutionForScale(115'001, full) == high, "Zooming out should demote after the band");
    require(basemapResolutionForScale(8'000, low) == full, "A rapid zoom should cross multiple boundaries");
    require(basemapResolutionForScale(60'000'000, full) == low, "A rapid zoom out should land at Low");
    require(worldTerrainZoom(basemapResolutionForScale(80'000'000)) == 3 &&
            worldTerrainZoom(basemapResolutionForScale(40'000'000)) == 5 &&
            worldTerrainZoom(basemapResolutionForScale(1'500'000)) == 7 &&
            worldTerrainZoom(basemapResolutionForScale(75'000)) == 9,
            "Relief did not track shoreline detail");
    const View equator{{}, 1000.0};
    const View northern{mercator(0, 60.0), 1000.0};
    require(std::abs(displayedScale(northern) * 2 - displayedScale(equator)) < 1e-8,
            "Mercator scale must use ground distance at the center latitude");
    require(displayedScale(equator, 500.0) == displayedScale(equator) * 0.5,
            "High DPI rendering must use drawable metres per pixel");
}

void checkTrackedPriority() {
    std::promise<void> started, release;
    auto ready = started.get_future();
    auto go = release.get_future();
    std::vector<int> order;
    WorkerPool workers(1);
    auto gate = workers.submit(Priority::criticalOverlay, [&] {
        started.set_value();
        go.wait_for(4s);
    });
    require(ready.wait_for(2s) == std::future_status::ready, "Worker did not start for priority test");
    const auto skipped = workers.tryPostTracked(Priority::visibleBasemap, [&] { order.push_back(9); });
    const auto promoted = workers.tryPostTracked(Priority::nearbyBasemap, [&] { order.push_back(2); });
    auto relief = workers.submit(Priority::shownRelief, [&] { order.push_back(3); });
    auto chart = workers.submit(Priority::visibleChart, [&] { order.push_back(1); });
    require(skipped && workers.cancelQueued(*skipped), "Queued obsolete work was not removed");
    require(promoted && workers.prioritize(*promoted, Priority::visibleBasemap), "Queued page was not promoted");
    release.set_value();
    gate.get();
    chart.get();
    relief.get();
    require(order == std::vector{1, 2, 3}, "An admitted basemap must follow official charts and precede relief");
}

class Directory {
public:
    Directory() {
        auto pattern = (fs::temp_directory_path() / "chart_api-basemap-runtime-XXXXXX").string();
        if (!::mkdtemp(pattern.data())) throw std::runtime_error("Cannot create basemap runtime test directory");
        path = pattern;
    }

    ~Directory() {
        std::error_code ignored;
        fs::remove_all(path, ignored);
    }

    fs::path path;
};

void createFixture(const fs::path& path) {
    registerGdalDrivers();
    auto* driver = GetGDALDriverManager()->GetDriverByName("ESRI Shapefile");
    require(driver != nullptr, "Shapefile fixture driver missing");
    const std::unique_ptr<GDALDataset, decltype(&GDALClose)> dataset(
        driver->Create(path.c_str(), 0, 0, 0, GDT_Unknown, nullptr), GDALClose);
    require(dataset != nullptr, "Could not create basemap fixture");
    OGRSpatialReference spatial;
    require(spatial.importFromEPSG(4326) == OGRERR_NONE, "Unable to set fixture CRS");
    spatial.SetAxisMappingStrategy(OAMS_TRADITIONAL_GIS_ORDER);
    auto* layer = dataset->CreateLayer(path.stem().c_str(), &spatial, wkbPolygon, nullptr);
    require(layer != nullptr, "Could not create fixture polygon layer");
    OGRLinearRing ring;
    ring.addPoint(0.01, 0.01);
    ring.addPoint(0.2, 0.01);
    ring.addPoint(0.2, 0.2);
    ring.addPoint(0.01, 0.2);
    ring.closeRings();
    OGRPolygon polygon;
    require(polygon.addRing(&ring) == OGRERR_NONE, "Could not add fixture ring");
    const std::unique_ptr<OGRFeature, decltype(&OGRFeature::DestroyFeature)> feature(
        OGRFeature::CreateFeature(layer->GetLayerDefn()), OGRFeature::DestroyFeature);
    require(feature->SetGeometry(&polygon) == OGRERR_NONE && layer->CreateFeature(feature.get()) == OGRERR_NONE,
            "Could not write fixture geometry");
}

BasemapSource source(const fs::path& shapefile, BasemapResolution resolution, std::string version) {
    return {resolution, shapefile, version, version, "© OpenStreetMap contributors", "ODbL-1.0", 0,
            fs::file_size(shapefile)};
}

constexpr Point viewport{400, 300};
const View local{mercator(0.1, 0.1), 1.0};
const View overview{mercator(0.1, 0.1), 10'000.0};

void waitFor(BasemapRuntime& map, View view, std::string_view wanted) {
    const auto until = TestClock::now() + 10s;
    do {
        map.update(view, viewport);
        if (map.settled() && map.profileReport().find(wanted) != std::string::npos) return;
        std::this_thread::sleep_for(1ms);
    } while (TestClock::now() < until);
    throw std::runtime_error("Basemap could not settle. " + map.profileReport());
}

void checkPaging(const fs::path& cache) {
    auto resources = std::make_shared<ResourceManager>();
    WorkerPool workers(1, resources);
    std::promise<void> firstWake;
    auto signalled = firstWake.get_future();
    std::atomic_flag wakeDelivered;
    BasemapRuntime map(workers, cache, resources, true, [&] {
        if (!wakeDelivered.test_and_set()) firstWake.set_value();
    });
    map.update(overview, viewport);
    require(signalled.wait_for(2s) == std::future_status::ready, "Asynchronous basemap discovery did not wake the UI");
    waitFor(map, overview, "resolution low");
    require(map.usingOsm(), "Installed low coverage was not used");
    require(!map.confirmPresentation() && map.profileReport().find("request-to-present p95 ms") != std::string::npos,
            "Visible coverage acceptance did not record its request-to-present latency");
    const auto coarse = map.renderSet().pages.front().geometry;
    map.update(local, viewport);
    require(std::ranges::any_of(map.renderSet().pages, [&](const auto& page) {
        return page.geometry == coarse && !page.target;
    }), "A new resolution cleared old coverage before replacement");
    waitFor(map, local, "resolution full");
    require(map.confirmPresentation(), "Acknowledged replacement did not retire fallback coverage");
    map.update(local, viewport);
    require(std::ranges::all_of(map.renderSet().pages, &BasemapRenderPage::target),
            "The previous resolution stayed visible after presentation");

    std::promise<void> started, release;
    auto ready = started.get_future();
    auto go = release.get_future();
    auto occupied = workers.submit(Priority::criticalOverlay, [&] {
        started.set_value();
        go.wait_for(4s);
    });
    require(ready.wait_for(2s) == std::future_status::ready, "Worker did not start for cancellation test");
    const View first{mercator(-50, 30), 1, 40, 70};
    const View second{mercator(179.999, -30), 1, -38, 69};
    map.update(first, viewport);
    map.update(second, viewport);
    release.set_value();
    occupied.get();
    waitFor(map, second, "resolution full");
    require(map.profileReport().find("cancelled pages 0 |") == std::string::npos,
            "Obsolete requests were not cancelled under rapid motion");
    require(map.usingOsm(), "Empty ocean partitions stopped the basemap from covering the view");
    for (int i = 0; i < 250; ++i) {
        const View moving{mercator(i * 1.43 - 179.0, (i % 31) - 15.0),
                          i % 3 ? 2.0 : 15'000.0, static_cast<double>(i % 70), static_cast<double>(i % 80)};
        map.update(moving, viewport);
    }
    require(resources->snapshot().bytes[static_cast<std::size_t>(ResourceKind::decodedBasemap)] <= (64U << 20),
            "Repeated pan/zoom exceeded the decoded basemap cap");
    waitFor(map, local, "resolution full");
    const std::array<const Chart*, 1> presented{map.renderSet().pages.back().geometry.get()};
    require(map.degradeForGpu(presented), "GPU pressure did not select a prepared coarser level");
    waitFor(map, local, "resolution low");
    // Destroy the controller and worker pool while speculative work may be pending.
}

void checkGeneration(const fs::path& cache, const fs::path& shapefile) {
    auto resources = std::make_shared<ResourceManager>();
    WorkerPool workers(2, resources, WorkerPool::CountPolicy::headless);
    BasemapRuntime map(workers, cache, resources);
    waitFor(map, local, "version first-full");
    const auto previous = map.renderSet().pages.front().geometry;
    static_cast<void>(prepareBasemap(cache, source(shapefile, BasemapResolution::full, "new-full"), 2, *resources));
    waitFor(map, local, "version new-full");
    require(std::ranges::any_of(map.renderSet().pages, [&](const auto& page) {
        return page.geometry == previous && !page.target;
    }), "Atomic generation replacement cleared the previous visible version");
    require(map.confirmPresentation(), "Atomic replacement was not acknowledged after presentation");
}

// The viewer keeps running while its pack is installed, updated and the
// replaced revision is deleted.
void checkPackRevisions(const fs::path& directory, const fs::path& shapefile) {
    const auto mount = [](std::vector<fs::path> roots) {
        const std::scoped_lock lock(currentPacks()->mutex);
        currentPacks()->roots = std::move(roots);
    };
    auto resources = std::make_shared<ResourceManager>();
    const auto revision = [&](const std::string& name) {
        const auto root = directory / "packs" / "world-shapes" / name;
        static_cast<void>(prepareBasemap(root, source(shapefile, BasemapResolution::full, name), 2, *resources));
        return root;
    };
    // The viewer creates its workers before the engine with its own registry.
    std::optional<WorkerPool> workers;
    {
        const PackScope elsewhere(std::make_shared<pack_roots_detail::Registry>());
        workers.emplace(2, resources, WorkerPool::CountPolicy::headless);
    }
    BasemapRuntime map(*workers, directory / "cache", resources);
    waitFor(map, local, "resolution natural-earth");
    const auto first = revision("pack-one");
    mount({first});
    waitFor(map, local, "version pack-one");
    mount({revision("pack-two")});
    fs::remove_all(first);
    waitFor(map, local, "version pack-two");
    require(map.usingOsm(), "The updated pack is not in use");
    mount({});
}

void checkCoarserOnly(const fs::path& cache) {
    auto resources = std::make_shared<ResourceManager>();
    WorkerPool workers(1, resources);
    BasemapRuntime map(workers, cache, resources);
    waitFor(map, overview, "resolution natural-earth");
    require(!map.usingOsm(), "World view tried to fall forward to installed full resolution");
    waitFor(map, local, "resolution full");
    require(map.usingOsm(), "Finer installed coverage should appear at an appropriate scale");
}

void checkResourcePressure(const fs::path& cache) {
    // Even a small land frame needs a bounded decompression workspace. Deny
    // that reservation to force an orderly fallback while indexes still fit.
    const auto resources = std::make_shared<ResourceManager>(ResourceBudgets{8U << 20, 96U << 10, 32U << 20, 16U << 20});
    WorkerPool workers(1, resources);
    BasemapRuntime map(workers, cache, resources);
    waitFor(map, local, "resolution natural-earth");
    require(!map.usingOsm() && map.profileReport().find("resource-limited pages 0 |") == std::string::npos,
            "Pressure did not report a safe prepared-geometry fallback");
}

void checkResourceRecovery(const fs::path& cache) {
    const auto resources = std::make_shared<ResourceManager>(ResourceBudgets{8U << 20, 2U << 20, 32U << 20, 16U << 20});
    WorkerPool workers(1, resources);
    BasemapRuntime map(workers, cache, resources);
    auto occupied = resources->tryReserve(ResourceKind::preparation, 2U << 20, Priority::visibleChart);
    require(occupied.has_value(), "Could not reserve the temporary budget for basemap recovery fixture");
    waitFor(map, local, "resolution natural-earth");
    require(!map.usingOsm() && map.profileReport().find("resource-limited pages 0 |") == std::string::npos,
            "The resource recovery fixture did not lose its prepared coverage");
    occupied.reset();
    waitFor(map, local, "resolution full");
    map.confirmPresentation();
    require(map.usingOsm(), "Free temporary resources did not restore a stationary basemap");
}

} // namespace

int main() {
    try {
        checkScale();
        checkTrackedPriority();
        Directory fixture;
        const auto shapefile = fixture.path / "land.shp";
        createFixture(shapefile);
        const ResourceManager resources;
        const auto cache = fixture.path / "both";
        static_cast<void>(prepareBasemap(cache, source(shapefile, BasemapResolution::low, "first-low"), 2, resources));
        static_cast<void>(prepareBasemap(cache, source(shapefile, BasemapResolution::full, "first-full"), 2, resources));
        checkPaging(cache);
        checkResourcePressure(cache);
        checkResourceRecovery(cache);
        checkGeneration(cache, shapefile);
        checkPackRevisions(fixture.path / "packed", shapefile);
        const auto fullOnly = fixture.path / "full-only";
        static_cast<void>(prepareBasemap(fullOnly, source(shapefile, BasemapResolution::full, "first-full"), 2, resources));
        checkCoarserOnly(fullOnly);
        std::cout << "Basemap runtime tests passed\n";
        return 0;
    } catch (const std::exception& exception) {
        std::cerr << exception.what() << '\n';
        return 1;
    }
}
