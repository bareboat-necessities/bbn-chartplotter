/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "app/cli/commands.hpp"
#include "hydro/hydro.hpp"
#include "ui/language.hpp"
#include "ui/magnification.hpp"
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
#include "enc/s101_text.hpp"
#include "downloader/osea_catalog.hpp"
#include "legacy_cm93v2/cm93.hpp"
#include "noaa/noaa_raster.hpp"
#include "portrayal/portrayal_dates.hpp"
#include "raster/brazil_chart_import.hpp"
#include "raster/brazil_chart_inputs.hpp"
#include "relief/relief_cache.hpp"
#include "relief/relief_loader.hpp"
#include "relief/world_relief.hpp"
#include "render/renderer.hpp"
#include "render/window_scale.hpp"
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

#include <bbn/chart/options.hpp>

namespace chart::app::cli {
namespace api = bbn::chart;



int integer(std::string_view input, std::string_view option, int minimum, int maximum) {
    int result{};
    const auto parsed = std::from_chars(input.data(), input.data() + input.size(), result);
    if (parsed.ec != std::errc{} || parsed.ptr != input.data() + input.size() ||
        result < minimum || result > maximum) {
        throw std::invalid_argument("Invalid value for " + std::string(option) +
                                    ". Expected an integer from " + std::to_string(minimum) +
                                    " to " + std::to_string(maximum));
    }
    return result;
}

double angle(std::string_view input, std::string_view option) {
    double result{};
    const auto parsed = std::from_chars(input.data(), input.data() + input.size(), result);
    if (parsed.ec != std::errc{} || parsed.ptr != input.data() + input.size() || !std::isfinite(result)) {
        throw std::invalid_argument(std::string(option) + " requires a finite angle in degrees");
    }
    return result;
}

float terrainSetting(std::string_view input, std::string_view option, float minimum, float maximum) {
    float result{};
    const auto parsed = std::from_chars(input.data(), input.data() + input.size(), result);
    if (parsed.ec != std::errc{} || parsed.ptr != input.data() + input.size() ||
        !std::isfinite(result) || result < minimum || result > maximum) {
        throw std::invalid_argument("Invalid value for " + std::string(option) + ". Expected a number from " +
                                    std::to_string(minimum) + " to " + std::to_string(maximum));
    }
    return result;
}

RadiusSelection radiusSelection(std::string_view input, std::string_view flag) {
    std::array<double, 3> components{};
    for (std::size_t index = 0; index < components.size(); ++index) {
        const auto comma = input.find(',');
        if ((comma == std::string_view::npos) != (index == components.size() - 1)) {
            throw std::invalid_argument(std::string(flag) + " requires longitude,latitude,nautical-miles");
        }
        components[index] = angle(input.substr(0, comma), flag);
        if (comma != std::string_view::npos) input.remove_prefix(comma + 1);
    }
    const auto [longitude, latitude, nauticalMiles] = components;
    if (std::abs(longitude) > 180 || std::abs(latitude) > 85 || nauticalMiles <= 0 || nauticalMiles > 500) {
        throw std::invalid_argument(std::string(flag) + " requires a map center and a radius greater than 0 and at most 500 NM");
    }
    constexpr double radians = std::numbers::pi / 180;
    constexpr double earthRadiusMetres = 6'371'008.8;
    const double radius = nauticalMiles * 1852 / earthRadiusMetres;
    const double latitudeSpan = radius / radians;
    const double south = std::max(-90.0, latitude - latitudeSpan);
    const double north = std::min(90.0, latitude + latitudeSpan);
    if (south == -90 || north == 90) return {{longitude, latitude}, {-180, south, 180, north}, nauticalMiles};
    const double longitudeSpan = std::asin(std::sin(radius) / std::cos(latitude * radians)) / radians;
    return {{longitude, latitude}, {std::remainder(longitude - longitudeSpan, 360.0), south,
            std::remainder(longitude + longitudeSpan, 360.0), north}, nauticalMiles};
}

bool selection(std::string_view input, std::string_view option, std::string_view enabled = "on",
               std::string_view disabled = "off") {
    if (input == enabled) {
        return true;
    }
    if (input == disabled) {
        return false;
    }
    throw std::invalid_argument(std::string(option) + " requires " + std::string(enabled) + " or " +
                                std::string(disabled));
}

chart::PortrayalDateRange dateRange(std::string_view input) {
    if (input.size() == 21 && input[10] == ',') {
        const auto first = chart::parse_portrayal_date(input.substr(0, 10));
        const auto last = chart::parse_portrayal_date(input.substr(11, 10));
        if (first && last && *first <= *last) {
            return {*first, *last};
        }
    }
    throw std::invalid_argument("--date-range requires YYYY-MM-DD,YYYY-MM-DD in chronological order");
}

chart::ChartPalette palette(std::string_view name) {
    if (name == "day") return chart::ChartPalette::day;
    if (name == "dusk") return chart::ChartPalette::dusk;
    if (name == "night") return chart::ChartPalette::night;
    throw std::invalid_argument("--palette requires day, dusk or night");
}

chart::SoundingUnit soundingUnit(std::string_view name) {
    if (name == "meters" || name == "metres") return chart::SoundingUnit::metres;
    if (name == "feet") return chart::SoundingUnit::feet;
    if (name == "fathoms") return chart::SoundingUnit::fathoms;
    throw std::invalid_argument("--sounding-units requires meters, feet or fathoms");
}

chart::DeclutterMode declutterMode(std::string_view name) {
    if (name == "standard") return chart::DeclutterMode::standard;
    if (name == "overview") return chart::DeclutterMode::overview;
    if (name == "full") return chart::DeclutterMode::full;
    throw std::invalid_argument("--declutter requires standard, overview or full");
}

unsigned inspectionMask(std::string_view name) {
    if (name == "all") return chart::allChartLayers;
    if (name == "nautical") return chart::nauticalChartLayers;
    if (const auto layer = std::ranges::find(builtInLayers, name, &BuiltInLayer::option);
        layer != builtInLayers.end()) return chart::layerBit(layer->layer);
    throw std::invalid_argument("Unrecognized --layer value: " + std::string(name));
}



chart::BasemapResolution basemapInstallLevel(std::string_view value) {
    if (const auto level = chart::parseBasemapResolution(value)) return *level;
    throw std::invalid_argument("--install-basemap requires low, medium, high, full or all");
}

// Options for charts from local files. The chain in parse() cannot grow, as
// Visual C++ limits the depth of nested blocks.
template<class Next>
bool importOption(std::string_view argument, const Next& next, Options& options) {
    if (argument == "--download-brazil-raster-snapshot") {
        options.downloadBrazilRasterSnapshot = true;
    } else if (argument == "--import-brazil-raster") {
        if (!options.brazilRasterDirectory.empty()) throw std::invalid_argument("--import-brazil-raster takes one folder");
        options.brazilRasterDirectory = next();
    } else if (argument == "--import-cm93") {
        if (!options.cm93Directory.empty()) throw std::invalid_argument("--import-cm93 takes one folder");
        options.cm93Directory = next();
    } else if (argument == "--apply-cm93-offsets") {
        options.cm93Offsets = true;
    } else {
        return false;
    }
    return true;
}

Options parse(int argc, char** argv) {
    Options options;
    auto settings = api::Options::defaults();
    bool explicitShades = false;
    const auto chooseReliefCommand = [&](ReliefCommand command) {
        if (options.reliefCommand) throw std::invalid_argument("Run one relief maintenance command at a time");
        options.reliefCommand = command;
    };
    bool positional = false;
    bool nativeOptions = false;
    bool explicitProviders = false;
    bool explicitCatalogueAge = false;
    bool explicitOffline = false;
    bool explicitReliefProviders = false;
    for (int i = 1; i < argc; ++i) {
        const std::string_view input = argv[i];
        const auto separator = !positional && input.starts_with("--") ? input.find('=') : std::string_view::npos;
        const auto argument = input.substr(0, separator);
        bool usedInlineValue = false;
        auto next = [&]() -> std::string_view {
            if (separator != std::string_view::npos) {
                usedInlineValue = true;
                const auto value = input.substr(separator + 1);
                if (value.empty()) {
                    throw std::invalid_argument("Missing value for " + std::string(argument));
                }
                return value;
            }
            const std::string_view value = i + 1 < argc ? argv[i + 1] : "";
            if (value.empty() || value.starts_with("--") || value == "-h") {
                throw std::invalid_argument("Missing value for " + std::string(argument));
            }
            ++i;
            return value;
        };
        auto nativeValue = [&] {
            nativeOptions = true;
            return next();
        };

        if (positional || !argument.starts_with('-')) {
            settings.charts.localInputs.emplace_back(argument);
        } else if (argument == "--") {
            positional = true;
        } else if (importOption(argument, next, options)) {
        } else if (argument == "--help" || argument == "-h") {
            options.help = true;
        } else if (argument == "--language") {
            chart::ui::selectLanguage(next());
        } else if (argument == "--cache-dir") {
            settings.storage.cacheDirectory = next();
        } else if (argument == "--chart-provider") {
            const auto id = next();
            const auto provider = chart::chartProviderById(id);
            if (!provider) {
                throw std::invalid_argument("Unavailable chart provider " + std::string(id) + "; see --list-chart-providers");
            }
            if (!std::exchange(explicitProviders, true)) options.sources.enableNoaa = false;
            if (*provider == chart::ChartProvider::noaa) {
                options.sources.enableNoaa = true;
            } else if (std::ranges::find(options.sources.providers, *provider) == options.sources.providers.end()) {
                options.sources.providers.push_back(*provider);
            }
        } else if (argument == "--list-chart-providers") {
            options.listChartProviders = true;
        } else if (argument == "--cell") {
            settings.charts.noaaCells.emplace_back(next());
        } else if (argument == "--chart-cell") {
            settings.charts.remoteCells.emplace_back(next());
        } else if (argument == "--area") {
            options.sources.area = chart::parseNoaaArea(next());
        } else if (argument == "--view") {
            options.view = chart::parseNoaaArea(next(), argument);
        } else if (argument == "--rotation") {
            settings.display.rotation = std::remainder(angle(next(), argument), 360.0);
        } else if (argument == "--tilt") {
            const auto tilt = angle(next(), argument);
            if (tilt < 0 || tilt > chart::maximumViewTilt) {
                throw std::invalid_argument("--tilt requires an angle from 0 to 80 degrees");
            }
            settings.display.tilt = tilt;
        } else if (argument == "--no-relief") {
            settings.terrain.enabled = false;
        } else if (argument == "--relief-mode") {
            const auto mode = std::ranges::find(terrainModes, next(), &TerrainPresentationOption::option);
            if (mode == terrainModes.end()) {
                throw std::invalid_argument("--relief-mode requires auto, standard, shaded, 3d or exploration");
            }
            options.reliefStyle.mode = mode->mode;
        } else if (argument == "--relief-tilt-threshold") {
            const auto threshold = angle(next(), argument);
            if (threshold < 0 || threshold >= chart::maximumViewTilt) {
                throw std::invalid_argument("--relief-tilt-threshold requires an angle in [0, 80) degrees");
            }
            settings.terrain.tiltThreshold = threshold;
        } else if (argument == "--relief-land-exaggeration" || argument == "--relief-depth-exaggeration") {
            (argument == "--relief-land-exaggeration" ? settings.terrain.landExaggeration :
                settings.terrain.depthExaggeration) = terrainSetting(next(), argument, 0.1F, 50.0F);
        } else if (argument == "--relief-shading") {
            settings.terrain.shadeStrength = terrainSetting(next(), argument, 0, 2);
        } else if (argument == "--relief-light-azimuth") {
            const auto degrees = std::fmod(angle(next(), argument), 360.0);
            settings.terrain.lightAzimuth = static_cast<float>(degrees < 0 ? degrees + 360.0 : degrees);
        } else if (argument == "--relief-light-elevation") {
            settings.terrain.lightElevation = terrainSetting(next(), argument, 0, 90);
        } else if (argument == "--relief-opacity") {
            settings.terrain.opacity = terrainSetting(next(), argument, 0, 1);
        } else if (argument == "--relief-lod-error") {
            settings.terrain.lodErrorPixels = terrainSetting(next(), argument, 1, 24);
        } else if (argument == "--relief-land" || argument == "--relief-water" ||
                   argument == "--relief-nautical" || argument == "--relief-labels" ||
                   argument == "--relief-aids") {
            const auto value = next();
            if (value != "on" && value != "off") {
                throw std::invalid_argument(std::string(argument) + " requires on or off");
            }
            if (argument == "--relief-nautical") {
                settings.display.nautical = value == "on";
            } else {
                const auto option = std::ranges::find(terrainLayers, argument, &TerrainLayerOption::option);
                options.reliefStyle.*(option->enabled) = value == "on";
            }
        } else if (argument == "--raster-scaling") {
            const auto value = next();
            auto& scaling = options.sources.meshRequest.rasterScaling;
            if (value == "original") scaling = chart::RasterScaling::original;
            else if (value == "smooth") scaling = chart::RasterScaling::smooth;
            else if (value == "detail") scaling = chart::RasterScaling::detail;
            else throw std::invalid_argument("--raster-scaling requires original, smooth or detail");
        } else if (argument == "--portrayal") {
            const auto value = next();
            if (value == "noaa") {
                options.portrayal = Portrayal::noaa;
            } else if (value == "native") {
                options.portrayal = Portrayal::native;
            } else {
                throw std::invalid_argument("--portrayal requires noaa or native");
            }
        } else if (argument == "--catalogue") {
            settings.storage.catalogue = nativeValue();
        } else if (argument == "--feature-db") {
            settings.storage.featureDatabase = next();
        } else if (argument == "--pick-tolerance") {
            settings.display.pickTolerance = integer(next(), argument, 0, 32);
        } else if (argument == "--palette") {
            options.sources.portrayal.palette = palette(nativeValue());
        } else if (argument == "--safety-depth") {
            settings.portrayal.safetyDepth = depth(nativeValue(), argument);
        } else if (argument == "--safety-contour") {
            settings.portrayal.safetyContour = depth(nativeValue(), argument);
        } else if (argument == "--shallow-contour") {
            settings.portrayal.shallowContour = depth(nativeValue(), argument);
        } else if (argument == "--deep-contour") {
            settings.portrayal.deepContour = depth(nativeValue(), argument);
        } else if (argument == "--depth-shades") {
            explicitShades = true;
            settings.portrayal.depthShades = selection(nativeValue(), argument, "2", "4")
                ? api::DepthShades::two : api::DepthShades::four;
        } else if (argument == "--shallow-pattern") {
            settings.portrayal.shallowPattern = selection(nativeValue(), argument);
        } else if (argument == "--contour-labels") {
            settings.portrayal.contourLabels = selection(nativeValue(), argument);
        } else if (argument == "--symbols") {
            settings.portrayal.simplifiedSymbols = selection(nativeValue(), argument, "simplified", "traditional");
        } else if (argument == "--boundaries") {
            settings.portrayal.plainBoundaries = selection(nativeValue(), argument, "plain", "symbolized");
        } else if (argument == "--data-quality") {
            settings.portrayal.dataQuality = selection(nativeValue(), argument);
        } else if (argument == "--shallow-water-dangers") {
            settings.portrayal.shallowWaterDangers = selection(nativeValue(), argument);
        } else if (argument == "--date-range") {
            options.sources.portrayal.date_range = dateRange(nativeValue());
        } else if (argument == "--label-scale") {
            settings.portrayal.labelScale = integer(nativeValue(), argument, 0, 100);
        } else if (argument == "--declutter") {
            options.display.visibility.mode = declutterMode(next());
        } else if (argument == "--symbol-density") {
            settings.display.symbolDensity = integer(next(), argument, 25, 200) / 100.0F;
        } else if (argument == "--sounding-density") {
            settings.display.soundingDensity = integer(next(), argument, 25, 200) / 100.0F;
        } else if (argument == "--soundings") {
            settings.display.soundings = selection(nativeValue(), argument);
        } else if (argument == "--grid") {
            settings.display.graticule = selection(next(), argument);
        } else if (argument == "--night-shadow") {
            settings.display.nightShadow = selection(next(), argument);
        } else if (argument == "--sounding-units") {
            options.display.soundingUnit = soundingUnit(nativeValue());
        } else if (argument == "--layer") {
            const auto layer = next();
            settings.display.layers = inspectionMask(layer);
            options.isolatedLayer = layer != "all";
            if (layer != "relief" && layer != "nautical" && layer != "all") nativeOptions = true;
        } else if (argument == "--msaa") {
            const auto samples = integer(next(), argument, 1, 4);
            if (samples == 3) throw std::invalid_argument("--msaa requires 1, 2 or 4");
            settings.display.samples = samples;
        } else if (argument == "--gpu-cache-mib") {
            settings.resources.gpuCacheMiB = integer(next(), argument, 8, 2048);
        } else if (argument == "--chart-cache-mib") {
            settings.resources.chartCacheMiB = integer(next(), argument, 8, 2048);
        } else if (argument == "--feature-writers") {
            settings.resources.featureWriters = integer(next(), argument, 1, 8);
        } else if (argument == "--prepare-memory-mib") {
            settings.resources.preparationMiB = integer(next(), argument, 8, 1024);
        } else if (argument == "--managed-cpu-mib") {
            settings.resources.managedCpuMiB = integer(next(), argument, 32, 3072);
        } else if (argument == "--gpu-memory-mib") {
            settings.resources.gpuMemoryMiB = integer(next(), argument, 24, 3072);
        } else if (argument == "--disk-cache-mib") {
            settings.storage.diskCacheMiB = integer(next(), argument, 32, 2048);
        } else if (argument == "--present") {
            const auto mode = next();
            if (mode == "mailbox") {
                settings.display.mailbox = true;
            } else if (mode == "fifo") {
                settings.display.mailbox = false;
            } else {
                throw std::invalid_argument("--present requires fifo or mailbox");
            }
        } else if (argument == "--profile") {
            settings.diagnostics.profile = true;
        } else if (argument == "--download-jobs") {
            settings.network.downloadJobs = integer(next(), argument, 1, 8);
        } else if (argument == "--prepare-jobs") {
            settings.resources.preparationJobs = integer(next(), argument, 1, std::numeric_limits<int>::max());
        } else if (argument == "--prefetch-nm") {
            settings.network.prefetchNm = integer(next(), argument, 0, 500);
        } else if (argument == "--refresh") {
            settings.network.refresh = true;
            options.sources.cellRefresh.manualSince = chart::refreshNow();
            options.sources.catalogueRefresh.manualSince = options.sources.cellRefresh.manualSince;
        } else if (argument == "--cell-max-age") {
            settings.network.cellAgeHours = integer(next(), argument, 0, 8760);
        } else if (argument == "--catalogue-max-age") {
            explicitCatalogueAge = true;
            settings.network.catalogueAgeHours = integer(next(), argument, 0, 8760);
        } else if (argument == "--download-tides" || argument == "--prepare-tides") {
            options.hydroTides = true;
        } else if (argument == "--download-currents" || argument == "--prepare-currents") {
            options.hydroCurrents = true;
        } else if (argument == "--no-tides") {
            options.noTides = true;
        } else if (argument == "--no-currents") {
            options.noCurrents = true;
        } else if (argument == "--hydro-days") {
            settings.hydro.days = integer(next(), argument, 1, 28);
        } else if (argument == "--hydro-provider") {
            options.hydroProvider = next();
            if (options.hydroProvider != "noaa" && options.hydroProvider != "canada" && options.hydroProvider != "xtide" &&
                options.hydroProvider != "norway")
                throw std::invalid_argument("Unknown --hydro-provider");
        } else if (argument == "--hydro-tcd") {
            settings.hydro.harmonicsFile = next();
        } else if (argument == "--hydro-region") {
            options.hydroRegion = chart::parseNoaaArea(next(), argument);
        } else if (argument == "--offline") {
            explicitOffline = settings.network.offline = true;
        } else if (argument == "--packs-only") {
            settings.network.packsOnly = true;
        } else if (argument == "--prepare-only") {
            options.prepareOnly = true;
        } else if (argument == "--prepare-cached") {
            options.prepareCached = true;
        } else if (argument == "--prepare-cell-list") {
            options.prepareCellList = next();
            if (options.prepareCellList.empty()) throw std::invalid_argument("Empty cell list path");
        } else if (argument == "--install-basemap") {
            if (options.basemapInstall) throw std::invalid_argument("--install-basemap takes one resolution");
            options.basemapInstall = basemapInstallLevel(next());
        } else if (argument == "--import-basemap") {
            if (!options.basemapImport.empty()) throw std::invalid_argument("--import-basemap takes one directory");
            options.basemapImport = next();
        } else if (argument == "--wrap-basemap-antimeridian") {
            options.wrapBasemapAntimeridian = true;
        } else if (argument == "--prepare-basemap") {
            options.prepareBasemap = true;
        } else if (argument == "--basemap-status") {
            options.basemapStatus = true;
        } else if (argument == "--basemap-only") {
            settings.basemap.only = true;
        } else if (argument == "--no-basemap-auto-download") {
            settings.basemap.autoDownload = false;
        } else if (argument == "--no-basemap") {
            settings.basemap.enabled = false;
        } else if (argument == "--prepare-cached-relief") {
            options.prepareCachedRelief = true;
        } else if (argument == "--list-relief-providers") {
            chooseReliefCommand(ReliefCommand::providers);
        } else if (argument == "--relief-provider-info") {
            chooseReliefCommand(ReliefCommand::providerInfo);
            const auto provider = next();
            options.reliefProviderInfo = chart::findReliefProvider(provider);
            if (!options.reliefProviderInfo) throw std::invalid_argument("Unknown relief provider " + std::string(provider));
        } else if (argument == "--relief-providers") {
            options.reliefProviders = chart::parseReliefProviders(next());
            explicitReliefProviders = true;
        } else if (argument == "--relief-auto-download") {
            settings.terrain.autoDownload = true;
        } else if (argument == "--no-relief-auto-download") {
            settings.terrain.autoDownload = false;
        } else if (argument == "--download-relief-world") {
            chooseReliefCommand(ReliefCommand::world);
        } else if (argument == "--import-relief-world") {
            chooseReliefCommand(ReliefCommand::importWorld);
            options.worldReliefImport = next();
            if (options.worldReliefImport.empty()) throw std::invalid_argument("--import-relief-world requires a file");
        } else if (argument == "--relief-resolution") {
            options.worldResolution = chart::parseWorldReliefResolution(next());
        } else if (argument == "--download-relief-radius") {
            chooseReliefCommand(ReliefCommand::radius);
            options.reliefDownloadRadius = radiusSelection(next(), argument);
        } else if (argument == "--download-relief-bbox") {
            chooseReliefCommand(ReliefCommand::bbox);
            const auto area = chart::parseNoaaArea(next(), argument);
            options.reliefDownloadBbox = chart::Bounds{area.west, area.south, area.east, area.north};
        } else if (argument == "--relief-cache-status") {
            chooseReliefCommand(ReliefCommand::status);
        } else if (argument == "--relief-cache-verify") {
            chooseReliefCommand(ReliefCommand::verify);
        } else if (argument == "--relief-cache-prune") {
            chooseReliefCommand(ReliefCommand::prune);
        } else if (argument == "--download-osea-europe" || argument == "--download-osea-australia" ||
                   argument == "--download-osea-japan" || argument == "--download-noaa-usa") {
            const auto provider = argument == "--download-noaa-usa" ? chart::ChartProvider::noaa
                                                                    : chart::ChartProvider::openseamap;
            const auto region = argument == "--download-osea-australia" ? chart::OseaRegion::australia :
                                argument == "--download-osea-japan" ? chart::OseaRegion::japan : chart::OseaRegion::europe;
            const auto request = std::pair{provider, region};
            if (std::ranges::find(options.downloadProviders, request) == options.downloadProviders.end())
                options.downloadProviders.push_back(request);
        } else if (argument == "--download-radius") {
            if (options.downloadRadius) throw std::invalid_argument("--download-radius takes one location and radius");
            options.downloadRadius = radiusSelection(next(), argument);
        } else if (argument == "--prepare-relief") {
            options.prepareOnly = true;
            options.prepareRelief = true;
        } else if (argument == "--relief-radius") {
            options.reliefRadiusArea = radiusSelection(next(), argument).bounds;
            options.prepareOnly = true;
            options.prepareRelief = true;
        } else if (argument == "--prepare-catalogue") {
            options.prepareCatalogue = true;
        } else if (argument == "--prune-cache") {
            options.pruneCache = true;
        } else if (argument == "--touch-crosshair") {
            options.touchCrosshair = true;
        } else if (argument == "--touch-controls") {
            const auto mode = next();
            if (mode != "auto" && mode != "on" && mode != "off") {
                throw std::invalid_argument("--touch-controls requires auto, on or off");
            }
            options.touchMode = mode == "auto" ? TouchMode::automatic : mode == "on" ? TouchMode::on : TouchMode::off;
        } else if (argument == "--ui-scale") {
            const auto scale = next();
            if (scale == "auto") options.uiScale.reset();
            else options.uiScale = terrainSetting(scale, argument, 0.5F, float(maximumWindowScale));
        } else if (argument == "--magnify") {
            options.magnify = terrainSetting(next(), argument, 1, float(maximumMagnification));
        } else if (argument == "--symbol-scale") {
            settings.display.symbolScale = terrainSetting(next(), argument, 1, float(maximumMagnification));
        } else if (argument == "--button-scale") {
            options.buttonScale = terrainSetting(next(), argument, 1, float(maximumMagnification));
        } else if (argument == "--overlay-demo") {
            options.overlayDemo = true;
        } else if (argument == "--overlay-benchmark") {
            options.overlayDemo = true;
            options.overlayBenchmark = true;
            settings.diagnostics.profile = true;
        } else if (argument == "--frames") {
            options.frames = integer(next(), argument, 1, 100000);
        } else if (argument == "--snapshot") {
            options.snapshot = next();
            if (options.snapshot.empty()) {
                throw std::invalid_argument("--snapshot requires an output path");
            }
        } else if (argument == "--size") {
            const auto value = next();
            const auto separator = value.find('x');
            if (separator == std::string_view::npos) {
                throw std::invalid_argument("Window size must be WIDTHxHEIGHT");
            }
            settings.display.width = integer(value.substr(0, separator), argument, 160, 16384);
            settings.display.height = integer(value.substr(separator + 1), argument, 160, 16384);
            options.explicitSize = true;
        } else {
            throw std::invalid_argument("Unknown option " + std::string(argument) + ". See --help.");
        }
        if (separator != std::string_view::npos && !usedInlineValue) {
            throw std::invalid_argument(std::string(argument) + " does not take a value");
        }
    }


    if (options.help) return options;
    if (settings.network.packsOnly && (explicitOffline || settings.network.refresh)) {
        throw std::invalid_argument("Choose one of --packs-only, --offline and --refresh");
    }
    if (settings.network.offline && settings.network.refresh)
        throw std::invalid_argument("Choose one of --refresh and --offline");
    // Translate parsed provider and portrayal vocabulary before validating the transaction.
    const auto bounds = [](const chart::ChartArea& b) { return api::GeoBounds{b.west, b.south, b.east, b.north}; };
    if (options.sources.area) settings.charts.area = bounds(*options.sources.area);
    if (options.view) settings.charts.view = bounds(*options.view);
    if (options.hydroRegion) settings.hydro.region = bounds(*options.hydroRegion);
    settings.hydro.provider = options.hydroProvider == "canada" ? api::HydroProvider::canada :
        options.hydroProvider == "xtide" ? api::HydroProvider::xtide :
        options.hydroProvider == "norway" ? api::HydroProvider::norway : api::HydroProvider::noaa;
    settings.hydro.tides = !options.noTides;
    settings.hydro.currents = !options.noCurrents;
    settings.charts.automaticRegionalProviders = !explicitProviders && settings.charts.localInputs.empty() &&
        options.portrayal != Portrayal::noaa;
    if (!options.sources.enableNoaa) settings.charts.providers.clear();
    for (auto provider : options.sources.providers)
        settings.charts.providers.push_back(static_cast<api::Provider>(provider));
    settings.charts.rasterScaling = static_cast<api::RasterScaling>(options.sources.meshRequest.rasterScaling);
    settings.display.soundingUnits = static_cast<api::Units>(options.display.soundingUnit);
    settings.display.declutter = static_cast<api::Density>(options.display.visibility.mode);
    settings.portrayal.mode = options.portrayal == Portrayal::noaa ? api::Portrayal::noaa :
        (nativeOptions || options.portrayal) ? api::Portrayal::native : api::Portrayal::automatic;
    settings.portrayal.palette = static_cast<api::Palette>(options.sources.portrayal.palette);
    settings.portrayal.language = chart::s101Language(chart::ui::language());
    if (auto range = options.sources.portrayal.date_range)
        settings.portrayal.dateRange = api::DateRange{range->first, range->last};
    settings.terrain.mode = static_cast<api::TerrainMode>(options.reliefStyle.mode);
    settings.terrain.showLand = options.reliefStyle.showLand;
    settings.terrain.showWater = options.reliefStyle.showWater;
    settings.terrain.showLabels = options.reliefStyle.showLabels;
    settings.terrain.showAids = options.reliefStyle.showAids;
    if (explicitReliefProviders) {
        auto& providers = settings.terrain.providers.emplace();
        for (std::size_t i = 0; i < options.reliefProviders.size(); ++i)
            if (options.reliefProviders[i]) providers.push_back(static_cast<api::ReliefProvider>(i));
    }
    if (auto valid = api::Options::validate(settings); !valid)
        throw std::invalid_argument(valid.error().message);

    options.sources.offline = settings.network.chartsOffline();
    options.packsOnly = options.sources.downloadPortrayal = settings.network.packsOnly;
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
    if (options.hydroTides || options.hydroCurrents) {
        if (options.hydroCurrents && options.hydroProvider != "noaa") throw std::invalid_argument("Currents require NOAA");
        if (!options.hydroRegion) throw std::invalid_argument("Specify --hydro-region W,S,E,N");
        if ((options.hydroTides && options.noTides) || (options.hydroCurrents && options.noCurrents))
            throw std::invalid_argument("Conflicting hydrographic options");
        if (options.sources.cacheDirectory.empty()) options.sources.cacheDirectory = chart::defaultCacheDirectory();
        return options;
    }

    if (options.reliefRadiusArea) {
        if (options.view || options.sources.area) {
            throw std::invalid_argument("Choose one of --relief-radius, --view, and --area for relief preparation");
        }
        if (!hasSources(options.sources)) options.sources.area = options.reliefRadiusArea;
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
        static_cast<int>(!options.basemapImport.empty()) + static_cast<int>(options.prepareBasemap) +
        static_cast<int>(options.basemapStatus);
    if (!options.downloadProviders.empty()) {
        if (options.downloadRadius || explicitProviders || options.reliefCommand || basemapCommands ||
            options.basemapOnly || options.explicitSize || options.tilt || options.rotation) {
            throw std::invalid_argument("Whole-catalogue downloads select their own providers without a radius or view");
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
    if (options.reliefCommand && (hasSources(options.sources) || options.view || options.downloadRadius ||
        options.prepareCached || options.prepareCachedRelief || options.prepareOnly || options.prepareCatalogue ||
        options.pruneCache || options.listChartProviders || options.overlayDemo || options.basemapOnly ||
        chartImport || basemapCommands || options.explicitSize || options.rotation || options.tilt ||
        options.frames || !options.snapshot.empty() ||
        options.portrayal == Portrayal::noaa || (options.sources.refresh && options.reliefCommand != ReliefCommand::world))) {
        throw std::invalid_argument("Relief maintenance commands run without chart inputs or view selections");
    }
    if (basemapCommands > 1 ||
        (basemapCommands && (hasSources(options.sources) || options.view || options.downloadRadius ||
         options.prepareCached || options.prepareCachedRelief || options.prepareOnly || options.prepareCatalogue ||
         options.pruneCache || options.listChartProviders || options.overlayDemo || options.basemapOnly ||
         chartImport || options.explicitSize || options.rotation || options.tilt || options.frames || !options.snapshot.empty() ||
         options.portrayal == Portrayal::noaa || (options.sources.refresh && !options.basemapInstall)))) {
        throw std::invalid_argument("Run one basemap maintenance command at a time, without chart or view selections");
    }
    if (options.basemapOnly && (hasSources(options.sources) || explicitProviders ||
        options.portrayal == Portrayal::noaa || options.downloadRadius || options.prepareOnly ||
        options.prepareCached || options.prepareCachedRelief || options.prepareCatalogue ||
        options.pruneCache || options.listChartProviders || options.overlayDemo || chartImport)) {
        throw std::invalid_argument("--basemap-only is a viewer mode without nautical chart selections");
    }
    if (!options.sources.enableNoaa && !options.sources.noaaCells.empty()) {
        throw std::invalid_argument("--cell requires the NOAA provider");
    }
    if (options.sources.cacheDirectory.empty()) options.sources.cacheDirectory = chart::defaultCacheDirectory();
    if (!options.downloadProviders.empty()) {
        options.sources.enableNoaa = false;
        for (const auto& [provider, region] : options.downloadProviders) {
            if (provider == chart::ChartProvider::noaa) options.sources.enableNoaa = true;
            else if (std::ranges::find(options.sources.providers, provider) == options.sources.providers.end())
                options.sources.providers.push_back(provider);
        }
    } else if (!explicitProviders && options.downloadRadius) {
        options.sources.automaticRegionalProviders = true;
        options.sources.providers.assign(chart::automaticChartProviders.begin(), chart::automaticChartProviders.end());
    } else if (!explicitProviders && (options.prepareCached || options.prepareCachedRelief)) {
        std::ranges::copy_if(chart::activeChartProviders, std::back_inserter(options.sources.providers),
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
        (hasSources(options.sources) || options.view || options.prepareOnly ||
        options.prepareCached || options.prepareCachedRelief || options.prepareCatalogue || options.pruneCache || options.listChartProviders ||
        chartImport || options.overlayDemo || options.portrayal == Portrayal::noaa || options.frames || !options.snapshot.empty())) {
        throw std::invalid_argument("Chart downloads are headless commands without chart inputs, view selections, or preparation");
    }
    if (options.downloadRadius && std::ranges::find(options.sources.providers, chart::ChartProvider::cm93) !=
                                      options.sources.providers.end()) {
        throw std::invalid_argument("CM93 charts cannot be downloaded. Import local files with --import-cm93");
    }
    if (options.prepareCachedRelief && (hasSources(options.sources) || options.view || options.prepareOnly ||
        options.prepareCached || options.sources.refresh || options.prepareCatalogue || options.pruneCache ||
        options.listChartProviders || chartImport || options.overlayDemo || options.portrayal == Portrayal::noaa || !options.reliefEnabled || options.tilt ||
        options.rotation || options.explicitSize || options.frames || !options.snapshot.empty())) {
        throw std::invalid_argument("--prepare-cached-relief is a headless offline command for cached relief without chart or view selections");
    }
    if (!options.prepareCellList.empty() && !options.prepareCached) {
        throw std::invalid_argument("--prepare-cell-list requires --prepare-cached");
    }
    if (options.prepareCached && (hasSources(options.sources) || options.view || options.prepareOnly ||
        options.portrayal == Portrayal::noaa || options.sources.refresh || options.prepareCatalogue ||
        options.pruneCache || options.listChartProviders || options.overlayDemo || options.frames ||
        !options.snapshot.empty() || (chartImport && options.cm93Directory.empty()))) {
        throw std::invalid_argument("--prepare-cached is a headless native ENC command for the cache without chart or view selections");
    }
    if (options.downloadBrazilRasterSnapshot && (options.sources.offline || !options.brazilRasterDirectory.empty())) {
        throw std::invalid_argument("--download-brazil-raster-snapshot requires online access and its own command");
    }
    if (options.cm93Offsets && options.cm93Directory.empty()) {
        throw std::invalid_argument("--apply-cm93-offsets requires --import-cm93");
    }
    if (!options.cm93Directory.empty() && (options.downloadBrazilRasterSnapshot || !options.brazilRasterDirectory.empty())) {
        throw std::invalid_argument("Import one kind of chart at a time");
    }
    if (chartImport && (hasSources(options.sources) || options.prepareCatalogue || options.prepareOnly ||
         options.pruneCache || options.listChartProviders || options.sources.refresh ||
         options.overlayDemo || options.frames || !options.snapshot.empty())) {
        throw std::invalid_argument("Chart import is a separate headless command");
    }
    if (options.listChartProviders && (options.prepareCatalogue || options.prepareOnly || options.pruneCache ||
                                       options.overlayDemo)) {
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
    if (options.overlayDemo && (hasSources(options.sources) || options.prepareOnly || options.prepareCatalogue ||
                                options.pruneCache || options.sources.refresh || options.portrayal == Portrayal::noaa)) {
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
