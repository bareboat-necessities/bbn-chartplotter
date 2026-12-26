#include "facade/processing/commands.hpp"
#include "facade/runtime/viewer.hpp"
#include "legacy_cm93v2/cm93.hpp"
#include "relief/relief_loader.hpp"
#include "runtime.hpp"
#include <algorithm>
namespace chart::app::cli {
Options resolve(bbn::chart::JobRequest request) {
    namespace api = bbn::chart;
    const bool explicitShades = request.explicitShades;
    const bool nativeOptions = request.nativeOptions;
    const bool explicitCatalogueAge = request.explicitCatalogueAge;
    const bool explicitProviders = request.explicitProviders;
    auto settings = std::move(request.configuration);
    if (auto valid = api::Options::validate(settings); !valid)
        throw std::invalid_argument(valid.error().message);
    const bool explicitReliefProviders = settings.terrain.providers.has_value();
    Options options;
    static_cast<api::BatchOptions&>(options) = std::move(request);
    options.packDirectory = settings.storage.packDirectory;
    auto area = [](const api::GeoBounds& box) { return ChartArea{box.west, box.south, box.east, box.north}; };
    if (settings.charts.area)
        options.sources.area = area(*settings.charts.area);
    if (settings.charts.view)
        options.view = area(*settings.charts.view);
    if (settings.hydro.region)
        options.hydroRegion = area(*settings.hydro.region);
    options.noTides = !settings.hydro.tides;
    options.noCurrents = !settings.hydro.currents;
    options.hydroProvider = std::array{"noaa", "canada", "xtide", "norway"}.at(unsigned(settings.hydro.provider));
    options.sources.enableNoaa = false;
    for (auto p : settings.charts.providers) {
        if (p == api::Provider::noaa)
            options.sources.enableNoaa = true;
        else if (p != api::Provider::local)
            options.sources.providers.push_back(ChartProvider(p));
    }
    options.sources.meshRequest.rasterScaling = RasterScaling(settings.charts.rasterScaling);
    options.display.soundingUnit = SoundingUnit(settings.display.soundingUnits);
    options.display.visibility.mode = DeclutterMode(settings.display.declutter);
    if (settings.portrayal.mode != api::Portrayal::automatic)
        options.portrayal = settings.portrayal.mode == api::Portrayal::noaa ? Portrayal::noaa : Portrayal::native;
    options.sources.portrayal.palette = ChartPalette(settings.portrayal.palette);
    if (auto d = settings.portrayal.dateRange)
        options.sources.portrayal.date_range = PortrayalDateRange{d->first, d->last};
    options.reliefStyle.mode = ReliefPresentation(settings.terrain.mode);
    options.reliefStyle.showLand = settings.terrain.showLand;
    options.reliefStyle.showWater = settings.terrain.showWater;
    options.reliefStyle.showLabels = settings.terrain.showLabels;
    options.reliefStyle.showAids = settings.terrain.showAids;
    if (explicitReliefProviders) {
        options.reliefProviders.fill(false);
        for (auto p : *settings.terrain.providers)
            options.reliefProviders.at(unsigned(p)) = true;
    }
    if (settings.network.refresh)
        options.sources.cellRefresh.manualSince = options.sources.catalogueRefresh.manualSince = refreshNow();
    applySettings(options, settings, explicitShades);
    if (options.hydroTides || options.hydroCurrents) {
        if (options.hydroCurrents && options.hydroProvider != "noaa")
            throw std::invalid_argument("Currents require NOAA");
        if (!options.hydroRegion)
            throw std::invalid_argument("Specify --hydro-region W,S,E,N");
        if ((options.hydroTides && options.noTides) || (options.hydroCurrents && options.noCurrents))
            throw std::invalid_argument("Conflicting hydrographic options");
        if (options.sources.cacheDirectory.empty())
            options.sources.cacheDirectory = chart::defaultCacheDirectory();
        return options;
    }

    if (options.reliefRadiusArea) {
        if (options.view || options.sources.area) {
            throw std::invalid_argument("Choose one of --relief-radius, --view, and --area for relief preparation");
        }
        if (!hasSources(options.sources))
            options.sources.area = options.reliefRadiusArea;
        options.view = options.reliefRadiusArea;
    }
    if (options.prepareRelief && options.sources.offline && !hasSources(options.sources) && !options.view) {
        options.prepareCachedRelief = true;
        options.prepareRelief = false;
        options.prepareOnly = false;
    }
    if (options.prepareCachedRelief && !explicitReliefProviders) {
        options.reliefProviders = chart::allCachedReliefProviders;
    }
    if (options.wrapBasemapAntimeridian && options.basemapImport.empty()) {
        throw std::invalid_argument("--wrap-basemap-antimeridian requires --import-basemap");
    }
    const auto basemapCommands = static_cast<int>(options.basemapInstall.has_value()) +
                                 static_cast<int>(!options.basemapImport.empty()) +
                                 static_cast<int>(options.prepareBasemap) + static_cast<int>(options.basemapStatus);
    if (!options.downloadProviders.empty()) {
        if (options.downloadRadius || explicitProviders || options.reliefCommand || basemapCommands ||
            options.basemapOnly || options.explicitSize || options.tilt || options.rotation) {
            throw std::invalid_argument(
                "Whole-catalogue downloads select their own providers without a radius or view");
        }
        // Check for new packs and cells even if the viewer already cached
        // an earlier release. Unchanged packages can still be reused.
        if (!options.sources.offline && !explicitCatalogueAge && !options.sources.refresh) {
            options.sources.catalogueRefresh.manualSince = chart::refreshNow();
        }
    }
    const bool chartImport = options.downloadBrazilRasterSnapshot || !options.brazilRasterDirectory.empty() ||
                             !options.cm93Directory.empty();
    if (options.worldResolution && options.reliefCommand != ReliefCommand::world &&
        options.reliefCommand != ReliefCommand::importWorld) {
        throw std::invalid_argument("--relief-resolution requires a world relief install or import");
    }
    if (options.reliefCommand &&
        (hasSources(options.sources) || options.view || options.downloadRadius || options.prepareCached ||
         options.prepareCachedRelief || options.prepareOnly || options.prepareCatalogue || options.pruneCache ||
         options.listChartProviders || options.overlayDemo || options.basemapOnly || chartImport || basemapCommands ||
         options.explicitSize || options.rotation || options.tilt || options.frames || !options.snapshot.empty() ||
         options.portrayal == Portrayal::noaa ||
         (options.sources.refresh && options.reliefCommand != ReliefCommand::world))) {
        throw std::invalid_argument("Relief maintenance commands run without chart inputs or view selections");
    }
    if (basemapCommands > 1 ||
        (basemapCommands &&
         (hasSources(options.sources) || options.view || options.downloadRadius || options.prepareCached ||
          options.prepareCachedRelief || options.prepareOnly || options.prepareCatalogue || options.pruneCache ||
          options.listChartProviders || options.overlayDemo || options.basemapOnly || chartImport ||
          options.explicitSize || options.rotation || options.tilt || options.frames || !options.snapshot.empty() ||
          options.portrayal == Portrayal::noaa || (options.sources.refresh && !options.basemapInstall)))) {
        throw std::invalid_argument("Run one basemap maintenance command at a time, without chart or view selections");
    }
    if (options.basemapOnly &&
        (hasSources(options.sources) || explicitProviders || options.portrayal == Portrayal::noaa ||
         options.downloadRadius || options.prepareOnly || options.prepareCached || options.prepareCachedRelief ||
         options.prepareCatalogue || options.pruneCache || options.listChartProviders || options.overlayDemo ||
         chartImport)) {
        throw std::invalid_argument("--basemap-only is a viewer mode without nautical chart selections");
    }
    if (!options.sources.enableNoaa && !options.sources.noaaCells.empty()) {
        throw std::invalid_argument("--cell requires the NOAA provider");
    }
    if (options.sources.cacheDirectory.empty())
        options.sources.cacheDirectory = chart::defaultCacheDirectory();
    if (!options.downloadProviders.empty()) {
        options.sources.enableNoaa = false;
        for (const auto& [provider, region] : options.downloadProviders) {
            if (provider == chart::ChartProvider::noaa)
                options.sources.enableNoaa = true;
            else if (std::ranges::find(options.sources.providers, provider) == options.sources.providers.end())
                options.sources.providers.push_back(provider);
        }
    } else if (!explicitProviders && options.downloadRadius) {
        options.sources.automaticRegionalProviders = true;
        options.sources.providers.assign(chart::automaticChartProviders.begin(), chart::automaticChartProviders.end());
    } else if (!explicitProviders && (options.prepareCached || options.prepareCachedRelief)) {
        std::ranges::copy_if(
            chart::activeChartProviders, std::back_inserter(options.sources.providers),
            [](auto provider) { return provider != chart::ChartProvider::noaa && !chart::isRasterProvider(provider); });
    } else if (settings.charts.automaticRegionalProviders) {
        options.sources.automaticRegionalProviders = true;
        options.sources.providers.assign(chart::automaticChartProviders.begin(), chart::automaticChartProviders.end());
        if (chart::hasCm93Charts(options.sources.cacheDirectory)) {
            options.sources.providers.push_back(chart::ChartProvider::cm93);
        }
    }
    for (const std::string_view id : options.sources.remoteCells) {
        const auto colon = id.find(':');
        const auto provider = chart::chartProviderById(id.substr(0, colon));
        if (colon == std::string_view::npos || colon + 1 == id.size() || !provider ||
            std::ranges::find(options.sources.providers, *provider) == options.sources.providers.end()) {
            throw std::invalid_argument("--chart-cell requires an enabled non-NOAA provider and a cell ID");
        }
    }
    if (!options.sources.providers.empty() && options.portrayal == Portrayal::noaa) {
        throw std::invalid_argument("Additional chart providers require native portrayal");
    }
    if ((options.downloadRadius || !options.downloadProviders.empty()) &&
        (hasSources(options.sources) || options.view || options.prepareOnly || options.prepareCached ||
         options.prepareCachedRelief || options.prepareCatalogue || options.pruneCache || options.listChartProviders ||
         chartImport || options.overlayDemo || options.portrayal == Portrayal::noaa || options.frames ||
         !options.snapshot.empty())) {
        throw std::invalid_argument(
            "Chart downloads are headless commands without chart inputs, view selections, or preparation");
    }
    if (options.downloadRadius &&
        std::ranges::find(options.sources.providers, chart::ChartProvider::cm93) != options.sources.providers.end()) {
        throw std::invalid_argument("CM93 charts cannot be downloaded. Import local files with --import-cm93");
    }
    if (options.prepareCachedRelief &&
        (hasSources(options.sources) || options.view || options.prepareOnly || options.prepareCached ||
         options.sources.refresh || options.prepareCatalogue || options.pruneCache || options.listChartProviders ||
         chartImport || options.overlayDemo || options.portrayal == Portrayal::noaa || !options.reliefEnabled ||
         options.tilt || options.rotation || options.explicitSize || options.frames || !options.snapshot.empty())) {
        throw std::invalid_argument(
            "--prepare-cached-relief is a headless offline command for cached relief without chart or view selections");
    }
    if (!options.prepareCellList.empty() && !options.prepareCached) {
        throw std::invalid_argument("--prepare-cell-list requires --prepare-cached");
    }
    if (options.prepareCached &&
        (hasSources(options.sources) || options.view || options.prepareOnly || options.portrayal == Portrayal::noaa ||
         options.sources.refresh || options.prepareCatalogue || options.pruneCache || options.listChartProviders ||
         options.overlayDemo || options.frames || !options.snapshot.empty() ||
         (chartImport && options.cm93Directory.empty()))) {
        throw std::invalid_argument(
            "--prepare-cached is a headless native ENC command for the cache without chart or view selections");
    }
    if (options.downloadBrazilRasterSnapshot && (options.sources.offline || !options.brazilRasterDirectory.empty())) {
        throw std::invalid_argument("--download-brazil-raster-snapshot requires online access and its own command");
    }
    if (options.cm93Offsets && options.cm93Directory.empty()) {
        throw std::invalid_argument("--apply-cm93-offsets requires --import-cm93");
    }
    if (!options.cm93Directory.empty() &&
        (options.downloadBrazilRasterSnapshot || !options.brazilRasterDirectory.empty())) {
        throw std::invalid_argument("Import one kind of chart at a time");
    }
    if (chartImport && (hasSources(options.sources) || options.prepareCatalogue || options.prepareOnly ||
                        options.pruneCache || options.listChartProviders || options.sources.refresh ||
                        options.overlayDemo || options.frames || !options.snapshot.empty())) {
        throw std::invalid_argument("Chart import is a separate headless command");
    }
    if (options.listChartProviders &&
        (options.prepareCatalogue || options.prepareOnly || options.pruneCache || options.overlayDemo)) {
        throw std::invalid_argument("--list-chart-providers is a separate command");
    }
    if (options.prepareCatalogue &&
        (hasSources(options.sources) || options.prepareOnly || !options.snapshot.empty() || options.sources.refresh)) {
        throw std::invalid_argument("--prepare-catalogue cannot be combined with chart inputs, --refresh, "
                                    "--prepare-only or --snapshot");
    }
    if (options.pruneCache && (options.prepareCatalogue || hasSources(options.sources) || options.prepareOnly ||
                               !options.snapshot.empty() || options.sources.refresh)) {
        throw std::invalid_argument("--prune-cache cannot be combined with chart inputs, --refresh, "
                                    "--prepare-catalogue, --prepare-only or --snapshot");
    }
    if (options.prepareOnly && !options.snapshot.empty()) {
        throw std::invalid_argument("--snapshot cannot be used with --prepare-only");
    }
    if (options.overlayDemo &&
        (hasSources(options.sources) || options.prepareOnly || options.prepareCatalogue || options.pruneCache ||
         options.sources.refresh || options.portrayal == Portrayal::noaa)) {
        throw std::invalid_argument("--overlay-demo uses the bundled coastline and simulated targets");
    }
    if (!options.reliefEnabled && options.prepareRelief) {
        throw std::invalid_argument("--no-relief cannot be combined with --prepare-relief or --relief-radius");
    }
    if (options.display.layers == chart::layerBit(chart::ChartLayer::relief)) {
        if (!options.reliefEnabled || options.reliefStyle.mode == chart::ReliefPresentation::standard) {
            throw std::invalid_argument("--layer relief requires relief to be enabled");
        }
        if (options.reliefStyle.mode == chart::ReliefPresentation::automatic) {
            options.reliefStyle.mode = chart::ReliefPresentation::exploration;
        }
    }
    if (options.reliefStyle.mode == chart::ReliefPresentation::standard) {
        options.display.layers &= ~chart::layerBit(chart::ChartLayer::relief);
    }
    if (!options.reliefEnabled && options.reliefStyle.mode != chart::ReliefPresentation::automatic) {
        throw std::invalid_argument("Choose one of --no-relief and --relief-mode");
    }
    if (!options.reliefEnabled && options.tilt) {
        *options.tilt = std::min(*options.tilt, options.reliefStyle.tiltThreshold);
    }
    if (options.prepareRelief && options.tilt && *options.tilt <= options.reliefStyle.tiltThreshold) {
        throw std::invalid_argument("--prepare-relief requires a tilt above the relief threshold");
    }
    if (options.prepareRelief && !options.tilt) {
        options.tilt = std::clamp(options.reliefStyle.tiltThreshold + 10.0, 70.0, chart::maximumViewTilt);
    }
    if (!options.tilt && (options.reliefStyle.mode == chart::ReliefPresentation::nautical3d ||
                          options.reliefStyle.mode == chart::ReliefPresentation::exploration)) {
        options.tilt = 65.0;
    }
    if (nativeOptions) {
        if (options.portrayal == Portrayal::noaa) {
            throw std::invalid_argument("Native portrayal settings require --portrayal native");
        }
        options.portrayal = Portrayal::native;
    }
    if (!options.showSoundings && !options.display.inspecting()) {
        options.display.layers &= ~chart::layerBit(chart::ChartLayer::soundings);
    }
    options.sources.allowBasicPortrayal = options.portrayal != Portrayal::native;
    options.sources.profilePreparation = options.rendering.profile;
    options.sources.textLanguage = std::move(settings.portrayal.language);
    return options;
}

} // namespace chart::app::cli
