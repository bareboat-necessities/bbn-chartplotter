/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "app/viewer.hpp"
#include "charts/chart_plan.hpp"
#include "charts/pack_inventory.hpp"
#include "core/navigation.hpp"
#include "downloader/peru_raster_catalog.hpp"
#include "noaa/noaa_catalog.hpp"
#include "noaa/noaa_cell.hpp"
#include "noaa/noaa_raster.hpp"
#include "raster/brazil_chart_inputs.hpp"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <stdexcept>
#include <utility>

namespace chart::app {

double depth(std::string_view input, std::string_view option) {
    double result{};
    const auto parsed = std::from_chars(input.data(), input.data() + input.size(), result);
    if (parsed.ec != std::errc{} || parsed.ptr != input.data() + input.size() ||
        !std::isfinite(result) || result < 0 || result > 100000000.0) {
        throw std::invalid_argument(std::string(option) + " requires a depth between 0 and 100000000 metres");
    }
    return result == 0.0 ? 0.0 : result;
}

bool hasSources(const chart::ChartSources& sources) {
    return sources.area || !sources.noaaCells.empty() || !sources.remoteCells.empty() || !sources.localInputs.empty();
}

chart::Bounds initialBounds(const std::optional<chart::NoaaArea>& area) {
    if (area) {
        const auto lower = chart::mercator(area->west, area->south);
        auto upper = chart::mercator(area->east, area->north);
        if (upper.x < lower.x) {
            upper.x += chart::worldWidth;
        }
        return {lower.x, lower.y, upper.x, upper.y};
    }
    constexpr double halfWorld = chart::worldWidth * 0.5;
    return {-halfWorld, -halfWorld, halfWorld, halfWorld};
}

RasterViewport rasterViewport(chart::View view, Point logical, int drawableWidth, int drawableHeight, double enlargement) {
    const auto bounds = chart::viewportBounds(view, logical);
    double imageWidth = drawableWidth;
    double imageHeight = drawableHeight;
    if (view.rotation != 0 || view.tilt != 0) {
        imageWidth *= (bounds.east - bounds.west) / (logical.x * view.metersPerPixel);
        imageHeight *= (bounds.north - bounds.south) / (logical.y * view.metersPerPixel);
    }
    const double scale = std::min({
        1.0, static_cast<double>(chart::maxNoaaRasterEdge) / std::max(imageWidth, imageHeight),
        std::sqrt(static_cast<double>(chart::maxNoaaRasterPixels) / (imageWidth * imageHeight))
    });
    return {bounds, static_cast<std::uint32_t>(std::max(1.0, std::floor(imageWidth * scale))),
            static_cast<std::uint32_t>(std::max(1.0, std::floor(imageHeight * scale))),
            noaaRasterDensity(scale * enlargement)};
}

Magnification startupMagnification(const Options& options, const Magnification& saved) {
    auto result = options.magnify ? Magnification{*options.magnify} : saved;
    if (options.symbolScale) result.symbols = options.symbolScale;
    if (options.buttonScale) result.buttons = options.buttonScale;
    return result;
}

namespace {

bool cachedNoaaArchive(const std::filesystem::path& cacheDirectory, const std::string& cell) {
    std::error_code error;
    return std::filesystem::is_regular_file(cacheDirectory / "noaa" / (cell + ".zip"), error);
}

// In a fresh profile start on real installed coverage instead of requesting
// a hard-coded New York cell from an unrelated region.
std::optional<NoaaArea> installedHome(const ChartSources& sources) {
    std::vector<std::pair<std::filesystem::file_time_type, std::filesystem::path>> roots;
    for (auto& root : chartPackRoots()) {
        std::error_code error;
        const auto time = std::filesystem::last_write_time(root, error);
        roots.emplace_back(error ? std::filesystem::file_time_type::min() : time, std::move(root));
    }
    // The latest installation is the one the user wants to see.
    std::ranges::stable_sort(roots, std::greater{}, &decltype(roots)::value_type::first);
    for (const auto& [time, root] : roots) {
        const auto id = root.parent_path().filename().string();
        const auto provider = id.starts_with("noaa-") ? ChartProvider::noaa :
            id.starts_with("osea-") ? ChartProvider::openseamap :
            id == "brazil-raster" ? ChartProvider::brasil : ChartProvider::peru;
        if (provider == ChartProvider::noaa ? !sources.enableNoaa :
            std::ranges::find(sources.providers, provider) == sources.providers.end()) continue;
        if (const auto home = packHome(root)) {
            return NoaaArea{std::remainder(home->west, 360.), home->south,
                            std::remainder(home->east, 360.), home->north};
        }
    }
    return {};
}

bool hasInstalledRegionalCharts(const chart::ChartSources& sources) {
    const auto database = sources.cacheDirectory / "chart-inventory.sqlite";
    std::error_code error;
    if (!std::filesystem::is_regular_file(database, error)) return false;
    try {
        const auto installed = chart::InventoryStore(database).installedGenerations();
        return std::ranges::any_of(installed, [&](const auto& cell) {
            return std::ranges::find(sources.providers, cell.provider) != sources.providers.end() &&
                !cell.manifest.is_absolute() && std::filesystem::is_regular_file(sources.cacheDirectory / cell.manifest, error);
        });
    } catch (const std::exception& failure) {
        std::clog << "Regional chart inventory: " << failure.what() << '\n';
        return false;
    }
}

} // namespace

std::string defaultCell(const chart::ChartSources& sources, bool recoverOffline) {
    const std::string initial = "US5NYCBG";
    if (!recoverOffline || !sources.offline || cachedNoaaArchive(sources.cacheDirectory, initial)) return initial;

    namespace fs = std::filesystem;
    std::error_code error;
    std::optional<std::pair<fs::file_time_type, std::string>> newest;
    for (fs::directory_iterator file(sources.cacheDirectory / "noaa", error), end; !error && file != end;
         file.increment(error)) {
        std::error_code infoError;
        if (file->path().extension() != ".zip" || !file->is_regular_file(infoError)) continue;
        const auto cell = file->path().stem().string();
        try {
            if (chart::normalizeNoaaCell(cell) != cell) continue;
        } catch (const std::runtime_error&) {
            continue;
        }
        const auto time = file->last_write_time(infoError);
        const auto candidate = std::pair{time, cell};
        if (!infoError && (!newest || candidate > *newest)) newest = candidate;
    }
    return newest ? newest->second : initial;
}

StartupPlan resolveStartup(const Options& options) {
    const bool batchMode = options.frames != 0 || !options.snapshot.empty();
    const bool coastlineSnapshot = batchMode && options.display.layers == chart::layerBit(chart::ChartLayer::coastline);
    const bool nativeSession = !batchMode && !options.basemapOnly && options.sources.localInputs.empty() &&
                               options.portrayal != Portrayal::noaa;
    const bool resume = nativeSession && !hasSources(options.sources) && !options.view;
    auto startupSources = options.sources;
    if (options.basemapOnly) {
        startupSources.enableNoaa = false;
        startupSources.providers.clear();
    }
    // A partial installed inventory must not replace the other sheets in
    // the archive or prevent the loader from opening a second provider.
    std::error_code catalogError;
    const bool cachedCatalog = startupSources.providerCatalogue || !chartPackRoots().empty() ||
        (options.sources.enableNoaa && std::filesystem::is_regular_file(
        options.sources.cacheDirectory / "noaa" / "catalog-v1.txt", catalogError)) ||
        std::ranges::any_of(options.sources.providers, [&](const auto provider) {
            if (provider == chart::ChartProvider::brasil) {
                return chart::BrazilRasterAvailability(startupSources.cacheDirectory).any() ||
                    std::filesystem::is_directory(startupSources.cacheDirectory / "providers/brasil/packages", catalogError);
            }
            if (provider == chart::ChartProvider::openseamap) {
                return std::ranges::any_of(chart::oseaRegions, [&](auto region) {
                    return std::filesystem::is_regular_file(chart::oseaCataloguePath(options.sources.cacheDirectory, region),
                                                            catalogError);
                });
            }
            return std::filesystem::is_regular_file(chart::providerCataloguePath(options.sources.cacheDirectory, provider),
                                                    catalogError);
        }) || (startupSources.offline && (hasInstalledRegionalCharts(startupSources) ||
            (std::ranges::find(startupSources.providers, chart::ChartProvider::peru) != startupSources.providers.end() &&
             !chart::cachedPeruRasterPackages(startupSources.cacheDirectory).empty())));
    auto saved = resume ? chart::readNoaaSession(options.sources.cacheDirectory) : std::nullopt;
    if (saved) {
        for (const auto& cell : saved->cells) {
            if (options.sources.enableNoaa && cachedNoaaArchive(options.sources.cacheDirectory, cell)) startupSources.noaaCells.push_back(cell);
        }
        if (options.sources.offline && !cachedCatalog && startupSources.noaaCells.empty()) saved.reset();
    }
    auto requestedView = options.view ? options.view : options.sources.area;
    if (resume && !saved && !requestedView) requestedView = installedHome(startupSources);
    // A camera position alone may have no installed nautical coverage.
    const bool optionalNauticalCoverage =
        (options.basemapEnabled && options.view && !hasSources(options.sources) && options.portrayal != Portrayal::noaa) ||
        (!options.display.showsNautical() && options.display.shows(chart::ChartLayer::relief) && requestedView &&
         options.sources.localInputs.empty() && options.sources.noaaCells.empty() && options.sources.remoteCells.empty());
    startupSources.optionalAreaCoverage = optionalNauticalCoverage;
    // A batch view given up front stays put, so its elevation can download
    // while the charts load.
    auto savedHome = saved ? std::optional{saved->view} : std::nullopt;
    if (savedHome) {
        savedHome->rotation = options.rotation.value_or(savedHome->rotation);
        savedHome->tilt = options.tilt.value_or(savedHome->tilt);
    }
    const bool followViewport = !batchMode && !options.basemapOnly && (!options.sources.localInputs.empty() ||
        !options.sources.offline || cachedCatalog || !options.sources.noaaCells.empty() ||
        !options.sources.remoteCells.empty());
    return {std::move(startupSources), std::move(saved), savedHome, requestedView, batchMode,
            coastlineSnapshot, nativeSession, resume, cachedCatalog, optionalNauticalCoverage, followViewport};
}

bool startsOnRasterCharts(const Options& options, const ChartSources& sources,
                          const std::optional<NoaaArea>& requestedView, View camera, Point logicalSize) {
    // The renderer leaves raster charts out of a view of single layers.
    if (options.display.inspecting()) return false;
    const auto fitted = presentationView(camera, options.display);
    if (usesRelief(fitted) && fitted.relief.mode != ReliefPresentation::shaded) return false;
    if (options.portrayal == Portrayal::noaa || std::ranges::any_of(sources.remoteCells, chart::rasterIdentity)) return true;
    return requestedView && std::ranges::any_of(
        chart::chartProvidersForView(sources.providers, chart::noaaViewport(fitted, logicalSize)), chart::isRasterProvider);
}

void selectStartupCharts(StartupPlan& plan, const Options& options, View camera, Point logicalSize,
                         double metresPerDrawablePixel, double symbolMargin) {
    // A fitted rectangle can end halfway down a tilted frame. Select cells
    // across the visible chart plane, including the tilt, without adding the
    // terrain displacement margin used by interactive prefetch.
    auto chartPlane = camera;
    chartPlane.relief.mode = chart::ReliefPresentation::standard;
    std::optional<ChartViewport> startupView;
    if (plan.requestedView || plan.saved) {
        startupView = chart::noaaViewport(plan.saved ? camera : chartPlane, logicalSize, symbolMargin);
        if (startupView->meshViewport) startupView->meshViewport->metresPerPixel = metresPerDrawablePixel;
    }
    auto& startupSources = plan.sources;
    const bool localTerrain = chart::usesRelief(camera) && !chart::usesWorldOverview(camera, logicalSize);
    if (plan.saved && (plan.cachedCatalog || startupSources.noaaCells.empty())) {
        startupSources.area = startupView->area;
    }
    if (plan.coastlineSnapshot) {
        startupSources.area.reset();
        startupSources.noaaCells.clear();
        startupSources.remoteCells.clear();
        startupSources.localInputs.clear();
    } else if (!hasSources(startupSources) && !options.basemapOnly) {
        const bool canUseCatalogue = !startupSources.offline || plan.cachedCatalog;
        const auto visibleProviders = plan.requestedView && canUseCatalogue
            ? chart::chartProvidersForView(startupSources.providers, *startupView)
            : std::vector<chart::ChartProvider>{};
        // A camera with a cached NOAA catalog can use the same fitted
        // footprint offline, including a headless --view snapshot. Other
        // providers in the cache cannot stand in for the NOAA catalog.
        std::error_code ignored;
        const bool viewportNoaa = plan.requestedView && startupSources.enableNoaa &&
            !chart::usesWorldOverview(camera, logicalSize) &&
            ((plan.followViewport && !startupSources.offline) ||
             (startupSources.offline && (hasNoaaPacks() || std::filesystem::is_regular_file(
                 startupSources.cacheDirectory / "noaa" / "catalog-v1.txt", ignored))));
        if (plan.requestedView && canUseCatalogue &&
            (viewportNoaa || (localTerrain && startupSources.enableNoaa && plan.cachedCatalog) ||
             !visibleProviders.empty())) {
            // A fitted rectangle can be narrower than the display. Include
            // adjacent scale-band sheets reaching the actual screen edges.
            const bool gridCells = std::ranges::any_of(visibleProviders, [](auto provider) {
                return provider == chart::ChartProvider::openseamap || provider == chart::ChartProvider::cm93;
            });
            const bool raster = std::ranges::any_of(visibleProviders, chart::isRasterProvider);
            startupSources.area = viewportNoaa || localTerrain || gridCells || raster ? startupView->area : *plan.requestedView;
        } else if (startupSources.enableNoaa && (!plan.requestedView || options.portrayal == Portrayal::noaa ||
                                                 (plan.batchMode && !plan.optionalNauticalCoverage))) {
            auto cell = defaultCell(startupSources, plan.resume);
            if (canUseCatalogue || cachedNoaaArchive(startupSources.cacheDirectory, cell)) {
                startupSources.noaaCells.push_back(std::move(cell));
            }
        }
    }
    if (startupView) {
        // Keep an explicit --area with a separate --view as a source limit.
        const bool fittedTilt = startupSources.area && !options.view && camera.tilt > 0 && startupView->maxUsageBand > 1;
        if (fittedTilt) {
            startupSources.area = startupView->area;
        }
        if (startupSources.area) startupSources.areaView = *startupView;
        if (plan.followViewport || fittedTilt || std::ranges::any_of(startupSources.providers, chart::isRasterProvider)) {
            startupSources.meshRequest.viewport = startupView->meshViewport;
        }
    }
    plan.expectInitialCharts = hasSources(startupSources) && !plan.optionalNauticalCoverage;
}

} // namespace chart::app
