#include "runtime.hpp"
#include "cache/preparation_profile.hpp"
#include "charts/cached_preparation.hpp"
#include "downloader/chart_provider.hpp"
#include "facade/runtime/background_loader.hpp"
#include "legacy_cm93v2/cm93.hpp"
#include "platform/files.hpp"
#include "relief/relief_loader.hpp"
#include "scheduler/resource_manager.hpp"
#include "scheduler/worker_pool.hpp"
#if defined(__aarch64__) || defined(__arm__)
#include <unistd.h>
#endif

namespace chart {
std::size_t decodedChartBudget(unsigned cacheMiB) {
    constexpr std::size_t mebibyte = 1024 * 1024;
    if (cacheMiB != 0)
        return cacheMiB * mebibyte;
    const auto physical = chart::platform::physicalMemory();
    if (!physical)
        return 256 * mebibyte;
    return static_cast<std::size_t>(std::clamp<std::uint64_t>(physical / 8, 64 * mebibyte, 1024 * mebibyte));
}

} // namespace chart
namespace chart::app {
namespace api = chart_api::chart;
namespace {
std::size_t sharedPhysicalBudget() {
#if defined(__aarch64__) || defined(__arm__)
    const auto pages = ::sysconf(_SC_PHYS_PAGES);
    const auto size = ::sysconf(_SC_PAGESIZE);
    if (pages > 0 && size > 0) {
        return static_cast<std::size_t>(std::min<std::uint64_t>(static_cast<std::uint64_t>(pages) * size / 2,
                                                                std::numeric_limits<std::size_t>::max()));
    }
#endif
    return 0;
}
} // namespace
void configureResources(Options& options) {
    constexpr std::size_t mebibyte = 1024 * 1024;
    const auto decoded = chart::decodedChartBudget(options.chartCacheMiB);
    // OpenCPN's XZ archives need a 64 MiB dictionary plus decoder memory.
    // Peru RAR and OSEA each reserve up to 128 MiB. Allow one decoder
    // plus its metadata when using automatic budgets on small boards.
    const bool largeDecoder =
        !options.managedCpuMiB && !options.basemapOnly &&
        std::ranges::any_of(options.sources.providers, [](auto provider) {
            return provider == chart::ChartProvider::peru || provider == chart::ChartProvider::openseamap;
        });
    // Optional jobs can use only 75% of the temporary budget. Leave
    // enough for one background XZ decoder even in --basemap-only.
    const bool autoBasemap = !options.managedCpuMiB && options.autoInstallBasemap();
    const auto minimumTemporary = (options.basemapInstall ? 80 : largeDecoder ? 144 : autoBasemap ? 96 : 32) * mebibyte;
    // Allow two dictionaries and one buffered 192 MiB stream on larger
    // hosts. Keep explicit limits and the smaller default on low RAM.
    const bool parallelArchives = options.basemapInstall && *options.basemapInstall >= chart::BasemapResolution::high &&
                                  options.preparationJobs.value_or(0) != 1 && !options.managedCpuMiB;
    auto automaticTemporary = parallelArchives ? std::clamp(decoded, minimumTemporary, 352 * mebibyte)
                                               : std::clamp(decoded / 2, minimumTemporary, 192 * mebibyte);
    if (options.prepareCached && !options.preparationMiB && !options.managedCpuMiB) {
        automaticTemporary = chart::cachedPreparationBudget(
            automaticTemporary, options.preparationJobs.value_or(chart::defaultWorkerCount() + 1),
            chart::platform::physicalMemory());
    }
    const auto temporary = options.preparationMiB ? options.preparationMiB * mebibyte : automaticTemporary;
    const auto cpu = options.managedCpuMiB ? options.managedCpuMiB * mebibyte : decoded + temporary + 64 * mebibyte;
    if (cpu <= temporary) {
        throw std::invalid_argument("Managed CPU memory must allow room for decoded charts as well as preparation");
    }
    const auto gpu = (options.gpuMemoryMiB ? options.gpuMemoryMiB : options.rendering.cacheMiB + 256) * mebibyte;
    options.sources.resources = std::make_shared<chart::ResourceManager>(
        chart::ResourceBudgets{cpu, temporary, gpu, options.diskCacheMiB * mebibyte, sharedPhysicalBudget()});
}
void applySettings(Options& options, api::EngineOptions& settings, bool explicitShades) {
    options.sources.offline = settings.network.chartsOffline();
    options.packsOnly = settings.network.packsOnly;
    options.sources.downloadPortrayal = false;
    options.sources.refresh = settings.network.refresh;
    options.sources.cellRefresh.maxAge = std::chrono::hours(settings.network.cellAgeHours);
    options.sources.catalogueRefresh.maxAge = std::chrono::hours(settings.network.catalogueAgeHours);
    if (explicitShades)
        options.sources.portrayal.two_shades = settings.portrayal.depthShades == api::DepthShades::two;
    options.width = settings.display.width;
    options.height = settings.display.height;
    options.rotation = settings.display.rotation;
    options.tilt = settings.display.tilt;
    options.symbolScale = settings.display.symbolScale;
    options.pickTolerance = settings.display.pickTolerance;
    options.display.nautical = settings.display.nautical;
    options.display.layers = settings.display.layers;
    options.showSoundings = settings.display.soundings;
    options.showGraticule = settings.display.graticule;
    options.showGraticuleFrame = settings.display.graticuleFrame;
    options.showNightShadow = settings.display.nightShadow;
    options.rendering.samples = settings.display.samples;
    options.rendering.mailbox = settings.display.mailbox;
    options.display.visibility.symbolDensity = settings.display.symbolDensity;
    options.display.visibility.soundingDensity = settings.display.soundingDensity;
    options.sources.cacheDirectory = std::move(settings.storage.cacheDirectory);
    options.sources.catalogue = std::move(settings.storage.catalogue);
    options.sources.featureDatabase = std::move(settings.storage.featureDatabase);
    options.diskCacheMiB = settings.storage.diskCacheMiB;
    options.sources.localInputs = std::move(settings.charts.localInputs);
    options.sources.noaaCells = std::move(settings.charts.noaaCells);
    options.sources.remoteCells = std::move(settings.charts.remoteCells);
    options.sources.downloadJobs = settings.network.downloadJobs;
    options.sources.prefetchNm = settings.network.prefetchNm;
    options.rendering.profile = settings.diagnostics.profile;
    options.chartCacheMiB = settings.resources.chartCacheMiB;
    options.preparationMiB = settings.resources.preparationMiB;
    options.managedCpuMiB = settings.resources.managedCpuMiB;
    options.gpuMemoryMiB = settings.resources.gpuMemoryMiB;
    options.rendering.cacheMiB = settings.resources.gpuCacheMiB;
    options.sources.featureWriters = settings.resources.featureWriters;
    options.preparationJobs = settings.resources.preparationJobs;
    options.basemapEnabled = settings.basemap.enabled;
    options.basemapOnly = settings.basemap.only;
    options.basemapAutoDownload = settings.basemap.autoDownload;
    options.reliefEnabled = settings.terrain.enabled;
    options.reliefAutoDownload = settings.terrain.autoDownload;
    options.reliefStyle.tiltThreshold = settings.terrain.tiltThreshold;
    options.reliefStyle.landExaggeration = settings.terrain.landExaggeration;
    options.reliefStyle.depthExaggeration = settings.terrain.depthExaggeration;
    options.reliefStyle.shadeStrength = settings.terrain.shadeStrength;
    options.reliefStyle.lightAzimuth = settings.terrain.lightAzimuth;
    options.reliefStyle.lightElevation = settings.terrain.lightElevation;
    options.reliefStyle.opacity = settings.terrain.opacity;
    options.reliefStyle.lodErrorPixels = settings.terrain.lodErrorPixels;
    options.reliefStyle.mode = ReliefPresentation(settings.terrain.mode);
    options.reliefStyle.showLand = settings.terrain.showLand;
    options.reliefStyle.showWater = settings.terrain.showWater;
    options.reliefStyle.showLabels = settings.terrain.showLabels;
    options.reliefStyle.showAids = settings.terrain.showAids;
    if (settings.terrain.providers) {
        options.reliefProviders.fill(false);
        for (auto p : *settings.terrain.providers)
            options.reliefProviders.at(unsigned(p)) = true;
    } else if (options.prepareCachedRelief) {
        options.reliefProviders = chart::allCachedReliefProviders;
    }
    if (auto region = settings.hydro.region)
        options.hydroRegion = ChartArea{region->west, region->south, region->east, region->north};
    options.noTides = !settings.hydro.tides;
    options.noCurrents = !settings.hydro.currents;
    options.hydroProvider = std::array{"noaa", "canada", "xtide", "norway"}.at(unsigned(settings.hydro.provider));
    options.hydroDays = settings.hydro.days;
    options.harmonicsFile = std::move(settings.hydro.harmonicsFile);
    options.sources.portrayal.safety_depth = settings.portrayal.safetyDepth;
    options.sources.portrayal.safety_contour = settings.portrayal.safetyContour;
    options.sources.portrayal.shallow_contour = settings.portrayal.shallowContour;
    options.sources.portrayal.deep_contour = settings.portrayal.deepContour;
    options.sources.portrayal.shallow_pattern = settings.portrayal.shallowPattern;
    options.sources.portrayal.show_contour_labels = settings.portrayal.contourLabels;
    options.sources.portrayal.simplified_symbols = settings.portrayal.simplifiedSymbols;
    options.sources.portrayal.plain_boundaries = settings.portrayal.plainBoundaries;
    options.sources.portrayal.data_quality = settings.portrayal.dataQuality;
    options.sources.portrayal.shallow_water_dangers = settings.portrayal.shallowWaterDangers;
    options.sources.portrayal.labelScale = settings.portrayal.labelScale;
}
void addRegionalProviders(ChartSources& sources) {
    auto add = [&](ChartProvider provider) {
        if (std::ranges::find(sources.providers, provider) == sources.providers.end())
            sources.providers.push_back(provider);
    };
    for (auto provider : automaticChartProviders)
        add(provider);
    if (hasCm93Charts(sources.cacheDirectory))
        add(ChartProvider::cm93);
}

Options sessionOptions(api::EngineOptions o, std::shared_ptr<ResourceManager> resources, SessionPurpose purpose) {
    Options options;
    options.prepareCachedRelief = purpose == SessionPurpose::cachedRelief;
    applySettings(options, o, true);
    auto& sources = options.sources;
    if (sources.cacheDirectory.empty())
        sources.cacheDirectory = defaultCacheDirectory();
    sources.enableNoaa = false;
    sources.automaticRegionalProviders = o.charts.automaticRegionalProviders && sources.localInputs.empty();
    for (auto p : o.charts.providers) {
        if (p == api::Provider::noaa)
            sources.enableNoaa = true;
        else if (p != api::Provider::local)
            sources.providers.push_back(static_cast<ChartProvider>(p));
    }
    if (sources.automaticRegionalProviders)
        addRegionalProviders(sources);
    auto bounds = [](api::GeoBounds b) { return ChartArea{b.west, b.south, b.east, b.north}; };
    if (o.charts.area)
        sources.area = bounds(*o.charts.area);
    if (o.charts.view)
        options.view = bounds(*o.charts.view);
    sources.meshRequest.rasterScaling = static_cast<RasterScaling>(o.charts.rasterScaling);
    if (o.portrayal.mode != api::Portrayal::automatic)
        options.portrayal = o.portrayal.mode == api::Portrayal::native ? Portrayal::native : Portrayal::noaa;
    sources.allowBasicPortrayal = options.portrayal != Portrayal::native;
    sources.textLanguage = o.portrayal.language;
    sources.portrayal.palette = static_cast<ChartPalette>(o.portrayal.palette);
    if (auto d = o.portrayal.dateRange)
        sources.portrayal.date_range = PortrayalDateRange{d->first, d->last};
    options.display.soundingUnit = static_cast<SoundingUnit>(o.display.soundingUnits);
    options.display.visibility.mode = static_cast<DeclutterMode>(o.display.declutter);
    if (!o.display.soundings)
        options.display.layers &= ~layerBit(ChartLayer::soundings);
    if (resources)
        sources.resources = std::move(resources);
    else
        configureResources(options);
    options.rendering.resources = sources.resources;
    return options;
}
} // namespace chart::app
