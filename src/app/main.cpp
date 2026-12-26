/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "app/cli/commands.hpp"
#include "packs/manager.hpp"
#include "packs/raster.hpp"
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
#include "legacy_cm93v2/cm93.hpp"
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

using namespace chart::app;
using namespace chart::app::cli;
using chart::Navigation;
using chart::Point;

namespace {
std::filesystem::path utf8Path(std::string_view name) {
    return std::u8string_view(reinterpret_cast<const char8_t*>(name.data()),name.size());
}
void configurePacks(const std::filesystem::path& root, const std::filesystem::path& cache) {
    bbn::packs::configure(root,bbn::packs::raster,
        [cache](const std::filesystem::path& media, bool offline, std::stop_token stop) {
            // The verified IHO bundle is acquired directly or supplied by the
            // user beside the USB manifest. All palettes share the same meshes.
            std::filesystem::path catalogue;
            if (!media.empty() && std::filesystem::is_regular_file(media / "Signed101_PC_2.1.0.zip"))
                catalogue = media / "Signed101_PC_2.1.0.zip";
            chart::prepareCatalogue(cache,catalogue,offline,stop);
        });
}
}

// Prepares only the requested camera from the charts that were just installed.
// An import must never start another provider or transfer.
void prepareInstalledView(chart::app::Options& options, chart::ChartProvider provider,
                          std::shared_ptr<const chart::ProviderCatalogue> catalogue) {
    options.prepareOnly = true;
    auto& sources = options.sources;
    sources.offline = true;
    sources.enableNoaa = false;
    sources.automaticRegionalProviders = false;
    sources.providers = {provider};
    const auto& area = *options.view;
    chart::Bounds view{area.west, area.south, area.east, area.north};
    if (view.east < view.west) view.east += 360;
    for (const auto& [id, cell] : *catalogue) {
        if (std::ranges::any_of(cell.coverage, [&](auto footprint) {
            return chart::providerCoverageIntersects(footprint, view);
        })) sources.remoteCells.push_back(id);
    }
    if (sources.remoteCells.empty()) {
        throw std::runtime_error("No installed " + std::string(chart::chartProvider(provider).title) +
                                 " charts overlap the requested view");
    }
    sources.providerCatalogue = std::move(catalogue);
}

int main(int argc, char** argv) {
    try {
        chart::platform::initializeRuntime();
#ifdef _WIN32
        SDL_SetMainReady();
#endif
        chart::ui::selectLanguage();
        std::filesystem::path packDirectory;
        bool managePacks=false;
        int kept=1;
        for (int i=1;i<argc;++i) {
            const std::string_view input(argv[i]);
            const auto arg = input.substr(0,input.find('='));
            if (arg=="--packs-dir") {
                if (arg.size()<input.size()) packDirectory=utf8Path(input.substr(arg.size()+1));
                else {
                    if (++i>=argc) throw std::invalid_argument("--packs-dir requires a directory");
                    packDirectory=utf8Path(argv[i]);
                }
                continue;
            }
            // A viewer setting, not a pack command.
            if (arg=="--packs-only") {
                argv[kept++]=argv[i];
                continue;
            }
            if (arg=="--with-3d" || arg=="--with-shapes" || arg=="--with-tides-currents") managePacks=true;
            if (arg.starts_with("--") && arg.find("pack")!=arg.npos &&
                (arg.starts_with("--pack-") || arg.ends_with("-pack") || arg.ends_with("-packs") ||
                 arg.find("-pack-")!=arg.npos || arg.find("-packs-")!=arg.npos)) managePacks=true;
            argv[kept++]=argv[i];
        }
        argc=kept;
        argv[argc]=nullptr;
        if (managePacks) {
            auto cache = chart::defaultCacheDirectory();
            bbn::packs::Console console;
            const auto useDirectory = [&](std::string_view option, const std::filesystem::path& path) {
                const auto text = path.u8string();
                console.viewer += ' ' + std::string(option) + " \"" +
                    std::string(reinterpret_cast<const char*>(text.data()),text.size()) + '"';
            };
            std::vector<std::string> commands;
            for (int i=1;i<argc;++i) {
                const std::string_view input(argv[i]);
                if (input=="--cache-dir") {
                    if (++i>=argc) throw std::invalid_argument("--cache-dir requires a directory");
                    cache=utf8Path(argv[i]);
                    useDirectory("--cache-dir",cache);
                } else if (input.starts_with("--cache-dir=")) {
                    cache=utf8Path(input.substr(input.find('=')+1));
                    useDirectory("--cache-dir",cache);
                } else if (input=="--packs-only") {
                    console.viewer += " --packs-only";
                } else commands.emplace_back(input);
            }
            if (packDirectory.empty()) packDirectory=cache/"packs";
            else useDirectory("--packs-dir",packDirectory);
            console.viewer.insert(0,"chartplotter");
            if (chart::platform::interactiveConsole()) console.agree = [] {
                std::cout << "Do you agree? Type yes to install: " << std::flush;
                std::string answer;
                std::getline(std::cin,answer);
                return answer=="yes" || answer=="Yes" || answer=="YES" || answer=="y" || answer=="Y";
            };
            configurePacks(packDirectory,cache);
            return bbn::packs::run(commands,std::cout,nullptr,console);
        }
        auto options = parse(argc, argv);
        if (packDirectory.empty()) packDirectory=options.sources.cacheDirectory/"packs";
        configurePacks(packDirectory,options.sources.cacheDirectory);
        if (options.help) {
            std::cout << usage;
            return 0;
        }
        if (options.hydroTides || options.hydroCurrents) {
            using namespace chart::hydro;
            const auto area = *options.hydroRegion;
            const double width = area.east - area.west;
            const chart::GeoPoint center{std::remainder(area.west + (width < 0 ? width + 360 : width) / 2, 360.),
                (area.south + area.north) / 2};
            int result{};
            if (options.hydroProvider == "canada") {
                if (!options.sources.offline)
                    std::cout << "CHS inventory " << prepareCanada(options.sources.cacheDirectory) << '\n';
                Request r{Product::tide,center};
                r.provider = Provider::canada;
                auto records = StationIndex(options.sources.cacheDirectory).nearby(r);
                for (const auto& s : records) std::cout << s.id << " " << s.name << " " << s.distance << " m\n";
                return records.empty() ? 1 : 0;
            }
            if (options.hydroProvider == "xtide") {
                Request r{Product::tide,center,options.hydroDays,true};
                if (options.harmonicsFile.empty()) throw std::invalid_argument("Provide --hydro-tcd FILE");
                auto count = prepareHarmonics(options.sources.cacheDirectory,options.harmonicsFile,r);
                std::cout << "Local harmonic tide series " << count << '\n';
                return count ? 0 : 1;
            }
            for (auto product : {Product::tide, Product::current}) {
                if (!(product == Product::tide ? options.hydroTides : options.hydroCurrents)) continue;
                Request request{product,center,options.hydroDays,options.sources.offline};
                if (options.hydroProvider == "norway") {
                    request.provider = Provider::norway;
                    std::cout << "Norwegian Mapping Authority, Hydrographic Service (CC BY 4.0), chart datum\n";
                }
                auto report = chart::hydro::prepare(options.sources.cacheDirectory,request);
                std::cout << (product == Product::tide ? "Tides" : "Currents") << " catalogue " << report.catalogue
                          << ", cached " << report.stations.size() << ", downloaded " << report.downloaded << std::endl;
                if (report.stations.empty()) result = 1;
            }
            return result;
        }
        if (options.listChartProviders) {
            for (const auto provider : chart::activeChartProviders) {
                const auto& descriptor = chart::chartProvider(provider);
                const bool enabled = provider == chart::ChartProvider::noaa ? options.sources.enableNoaa :
                    std::ranges::find(options.sources.providers, provider) != options.sources.providers.end();
                std::cout << descriptor.id << "  " << descriptor.title << "  " << descriptor.product
                          << "  " << (enabled ? (options.sources.automaticRegionalProviders &&
                              provider != chart::ChartProvider::noaa ? "automatic" : "enabled") : "disabled")
                          << "  " << descriptor.terms << '\n';
                if (provider == chart::ChartProvider::openseamap) {
                    for (auto region : chart::oseaRegions) {
                        const auto status = chart::readRefreshStatus(
                            chart::oseaCataloguePath(options.sources.cacheDirectory, region));
                        std::cout << "  " << chart::oseaProvider(region).title;
                        if (status.lastSuccess != chart::RefreshTime{}) std::cout << " last checked " << status.lastSuccess;
                        if (!status.failure.empty()) std::cout << " check failed " << status.failure;
                        std::cout << '\n';
                    }
                    continue;
                }
                const auto catalogue = provider == chart::ChartProvider::noaa
                    ? options.sources.cacheDirectory / "noaa" / "catalog-v1.txt"
                    : chart::providerCataloguePath(options.sources.cacheDirectory, provider);
                const auto status = chart::readRefreshStatus(catalogue);
                if (status.lastSuccess != chart::RefreshTime{}) std::cout << "  Last successful check " << status.lastSuccess << '\n';
                if (!status.failure.empty()) std::cout << "  Last check failed " << status.failure << '\n';
            }
            std::cout << "euris  Inland ENC  production API credentials required, adapter unavailable\n"
                         "linz  ENC via S-63  requires authorized OEM support and permits\n"
                         "kartverket  PRIMAR ENC licensed, open depth adapter unavailable\n";
            return 0;
        }
        if (options.prepareCatalogue) {
            const auto started = std::chrono::steady_clock::now();
            const auto built = chart::prepareCatalogue(options.sources.cacheDirectory, options.sources.catalogue,
                                                       options.sources.portrayalOffline());
            const std::chrono::duration<double> elapsed = std::chrono::steady_clock::now() - started;
            std::cout << "Portrayal catalogue prepared in " << (options.sources.cacheDirectory / "portrayal").string()
                      << " (" << built << " atlas(es) built, " << elapsed.count() << " s)\n";
            return 0;
        }
        if (options.pruneCache) {
            reportPruned(chart::pruneCache(options.sources.cacheDirectory));
            return 0;
        }
        if (options.basemapStatus) {
            printBasemapStatus(options.sources.cacheDirectory);
            return 0;
        }
        constexpr std::size_t mebibyte = 1024 * 1024;
        const auto decoded = chart::decodedChartBudget(options.chartCacheMiB);
        // OpenCPN's XZ archives need a 64 MiB dictionary plus decoder memory.
        // Peru RAR and OSEA each reserve up to 128 MiB. Allow one decoder
        // plus its metadata when using automatic budgets on small boards.
        const bool largeDecoder = !options.managedCpuMiB && !options.basemapOnly &&
            std::ranges::any_of(options.sources.providers, [](auto provider) {
                return provider == chart::ChartProvider::peru || provider == chart::ChartProvider::openseamap;
            });
        // Optional jobs can use only 75% of the temporary budget. Leave
        // enough for one background XZ decoder even in --basemap-only.
        const bool autoBasemap = !options.managedCpuMiB && options.autoInstallBasemap();
        const auto minimumTemporary = (options.basemapInstall ? 80 : largeDecoder ? 144 : autoBasemap ? 96 : 32) * mebibyte;
        // Allow two dictionaries and one buffered 192 MiB stream on larger
        // hosts. Keep explicit limits and the smaller default on low RAM.
        const bool parallelArchives = options.basemapInstall &&
            *options.basemapInstall >= chart::BasemapResolution::high &&
            options.preparationJobs.value_or(0) != 1 && !options.managedCpuMiB;
        auto automaticTemporary = parallelArchives
            ? std::clamp(decoded, minimumTemporary, 352 * mebibyte)
            : std::clamp(decoded / 2, minimumTemporary, 192 * mebibyte);
        if (options.prepareCached && !options.preparationMiB && !options.managedCpuMiB) {
            automaticTemporary = chart::cachedPreparationBudget(automaticTemporary,
                options.preparationJobs.value_or(chart::defaultWorkerCount() + 1), chart::platform::physicalMemory());
        }
        const auto temporary = options.preparationMiB ? options.preparationMiB * mebibyte : automaticTemporary;
        const auto cpu = options.managedCpuMiB ? options.managedCpuMiB * mebibyte :
            decoded + temporary + 64 * mebibyte;
        if (cpu <= temporary) {
            throw std::invalid_argument("Managed CPU memory must allow room for decoded charts as well as preparation");
        }
        const auto gpu = (options.gpuMemoryMiB ? options.gpuMemoryMiB : options.rendering.cacheMiB + 256) * mebibyte;
        options.sources.resources = std::make_shared<chart::ResourceManager>(chart::ResourceBudgets{
            cpu, temporary, gpu, options.diskCacheMiB * mebibyte, sharedPhysicalBudget()
        });
        if (options.reliefCommand) return runReliefCommand(options);
        if (options.downloadRadius || !options.downloadProviders.empty()) {
            downloadCharts(options);
            return 0;
        }
        if (options.downloadBrazilRasterSnapshot || !options.brazilRasterDirectory.empty()) {
            if (options.downloadBrazilRasterSnapshot) {
                std::cout << "OpenCPN Brazil raster snapshot " << chart::brazilRasterSnapshotDate << std::endl;
            }
            const auto installed = options.downloadBrazilRasterSnapshot
                ? chart::importBrazilRasterSnapshot(options.sources.cacheDirectory, std::cout,
                                                   options.sources.resources.get())
                : chart::importBrazilRasterCharts(chart::discoverBrazilRasterSheets(options.brazilRasterDirectory),
                                                 options.sources.cacheDirectory, std::cout,
                                                 options.sources.resources.get());
            std::cout << "Brazil raster sheets | installed " << installed.imported
                      << " | retained " << installed.retained << " | rejected " << installed.rejected << '\n';
            if (!installed.imported && !installed.retained) return 1;
            if (!options.view) return 0;
            prepareInstalledView(options, chart::ChartProvider::brasil,
                                 chart::openInstalledBrazilRasterCatalogue(options.sources.cacheDirectory));
        }
        if (!options.cm93Directory.empty()) {
            const auto imported = chart::importCm93Charts(options.cm93Directory, options.sources.cacheDirectory,
                                                          std::cout, {.applyOffsets = options.cm93Offsets,
                                                                      .workers = options.preparationJobs.value_or(0)});
            std::cout << "CM93 cells | imported " << imported.imported << " | retained " << imported.retained
                      << " | rejected " << imported.rejected << '\n';
            if (imported.withOffsets) {
                std::cout << "CM93 position offsets | stated by " << imported.withOffsets << " imported cells | largest "
                          << std::lround(imported.largestOffset) << " m | "
                          << (options.cm93Offsets ? "applied" : "not applied, see --apply-cm93-offsets") << '\n';
            }
            if (!imported.imported && !imported.retained) return 1;
            auto& sources = options.sources;
            const auto cm93 = chart::ChartProvider::cm93;
            if (options.prepareCached) {
                sources.enableNoaa = false;
                sources.automaticRegionalProviders = false;
                sources.providers = {cm93};
            } else if (options.view) {
                // The cells are local, but the IHO symbols may not be in the cache yet.
                // They only improve the picture, so continue without them.
                if (!sources.portrayalOffline()) {
                    try {
                        chart::prepareCatalogue(sources.cacheDirectory, sources.catalogue, /*offline=*/false);
                    } catch (const std::exception& error) {
                        if (!sources.allowBasicPortrayal || !sources.catalogue.empty()) throw;
                        std::cerr << "chartplotter: cannot get the S-101 symbols: " << error.what() << '\n';
                    }
                }
                prepareInstalledView(options, cm93, chart::openProviderCatalogue(cm93, sources.cacheDirectory, {},
                                                                                 /*offline=*/true, {}));
            } else {
                std::cout << "Prepare all imported cells with: chartplotter --chart-provider cm93 --prepare-cached"
                          << chart::cacheDirectoryOption(sources.cacheDirectory) << '\n';
                return 0;
            }
        }
        options.rendering.resources = options.sources.resources;
        if (options.overlayDemo) {
            showOverlayDemo(options);
            return 0;
        }
        const bool basemapMaintenance = options.basemapInstall || !options.basemapImport.empty() || options.prepareBasemap;
        const bool headlessPreparation = options.prepareCached || options.prepareCachedRelief ||
                                         options.prepareOnly || basemapMaintenance;
        if (!basemapMaintenance && !options.prepareCached && !options.prepareCachedRelief) {
            pruneDaily(options.sources.cacheDirectory);
        }
        const auto workerPolicy = headlessPreparation ? chart::WorkerPool::CountPolicy::headless
                                                      : chart::WorkerPool::CountPolicy::automaticLimit;
        const auto defaultWorkers = headlessPreparation ? 0U : chart::defaultWorkerCount();
        chart::WorkerPool preparation(options.preparationJobs.value_or(defaultWorkers),
                                      options.sources.resources, workerPolicy);
        if (options.rendering.profile) {
            std::clog << "Preparation workers: " << preparation.size() << '\n';
            if (options.prepareCached) {
                std::clog << "Cached preparation budget: " << temporary / mebibyte << " MiB temporary, "
                          << cpu / mebibyte << " MiB managed CPU memory\n";
            }
            if (options.preparationJobs) {
                std::clog << "Preparation worker request | " << *options.preparationJobs << " explicit";
                if (*options.preparationJobs > preparation.size()) std::clog << " | limited by viewer CPU budget";
                std::clog << '\n';
            } else {
                std::clog << "Preparation worker request | automatic\n";
            }
        }
        if (options.prepareCached) {
            std::exception_ptr basemapFailure;
            try {
                // An import prepares only its own charts.
                if (options.cm93Directory.empty()) {
                    const auto sources = chart::installedBasemapSources(options.sources.cacheDirectory);
                    prepareBasemapSources(options, preparation, sources);
                }
            } catch (...) {
                basemapFailure = std::current_exception();
            }
            prepareCachedEnc(options, preparation);
            if (basemapFailure) std::rethrow_exception(basemapFailure);
        } else if (basemapMaintenance) {
            const auto& cache = options.sources.cacheDirectory;
            std::vector<chart::BasemapSource> sources;
            if (options.basemapInstall) {
                sources = chart::installBasemapSources(cache, *options.basemapInstall, options.sources.offline,
                    options.sources.refresh, {}, options.sources.resources.get(), reportBasemapSourceProgress,
                    {.downloadJobs = options.sources.downloadJobs, .profile = options.rendering.profile,
                     .decodeJobs = preparation.size()});
                std::erase_if(sources, [&](const auto& source) { return source.resolution > *options.basemapInstall; });
            } else if (!options.basemapImport.empty()) {
                sources = chart::importBasemapSources(cache, options.basemapImport, {},
                    options.sources.resources.get(), options.wrapBasemapAntimeridian);
            } else {
                sources = chart::installedBasemapSources(cache);
            }
            prepareBasemapSources(options, preparation, sources);
            if (sources.empty()) std::cout << "No basemap sources installed\n";
        } else if (options.prepareCachedRelief) {
            prepareCachedRelief(options, preparation);
        } else if (options.prepareOnly) {
            prepare(options, preparation);
            const auto disk = chart::trimChartCacheToBudget(options.sources.cacheDirectory,
                                                            options.sources.resources->snapshot().budget.diskBytes);
            options.sources.resources->observeDiskCache(disk.retainedBytes);
            options.sources.resources->recordEvictions(disk.removed.entries);
            if (disk.overBudget) std::clog << "Disposable chart cache remains above its disk quota\n";
        } else {
            show(options, preparation);
        }
        if (options.rendering.profile) reportResources(*options.sources.resources, preparation);
    } catch (const std::exception& error) {
        std::cerr << "chartplotter: " << error.what() << '\n';
        return 1;
    }
}
