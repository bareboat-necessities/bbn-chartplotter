/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "downloader/chart_provider.hpp"
#include "charts/charts.hpp"
#include "charts/inventory_store.hpp"
#include "downloader/brazil_raster_catalog.hpp"
#include "downloader/downloads.hpp"
#include "downloader/enc_archive.hpp"
#include "downloader/elwis_catalog.hpp"
#include "downloader/openseamap_catalog.hpp"
#include "downloader/peru_raster_catalog.hpp"
#include "downloader/usace_catalog.hpp"
#include "noaa/noaa_cell.hpp"
#include "raster/brazil_chart_import.hpp"
#include "scheduler/resource_manager.hpp"
#include "util/cache_file.hpp"
#include "util/cache_lock.hpp"

#include <algorithm>
#include <stdexcept>
#include <unordered_set>

namespace chart {
namespace {

namespace fs = std::filesystem;

constexpr ProviderDescriptor noaa{ChartProvider::noaa, "noaa", "marine-s57", "NOAA ENC", "NOAA",
    "https://nauticalcharts.noaa.gov/charts/noaa-enc.html", "", ProductProfile::marineS57,
    DeliveryProtection::none, 128ULL << 20, maxEncArchiveBytes, 4, nullptr};
constexpr ProviderDescriptor usace{ChartProvider::usace, "usace", "ienc-2.4", "USACE Inland ENC", "USACE",
    "https://ienccloud.us/ienc_s57.html",
    usaceCatalogueUrl, ProductProfile::inlandEnc24, DeliveryProtection::none, maxUsaceCatalogueBytes, 128ULL << 20, 2, readUsaceCatalogue};

constexpr ProviderDescriptor elwis{ChartProvider::elwis, "elwis", "ienc-2.4", "ELWIS Inland ENC",
    elwisProducer, elwisTermsUrl, elwisCatalogueUrl, ProductProfile::inlandEnc24, DeliveryProtection::none,
    elwisCatalogueBytes, 128ULL << 20, 2, readElwisCatalogue, "catalog-v1.xml", ".zip", elwisCoverageIntersects};

constexpr ProviderDescriptor brasil{ChartProvider::brasil, "brasil", "bsb-kap", "Brazil DHN/CHM raster",
    brazilRasterProducer, brazilRasterCatalogueUrl, brazilRasterCatalogueUrl,
    ProductProfile::rasterBsb, DeliveryProtection::none, brazilRasterCatalogueBytes, 128ULL << 20, 2,
    readBrazilRasterCatalogue, "catalog-v1.html", ".zip", brazilRasterCoverageIntersects};
constexpr ProviderDescriptor peru{ChartProvider::peru, "peru", "bsb-kap", "Peru DIHIDRONAV raster",
    peruRasterProducer, peruRasterTermsUrl, peruRasterCatalogueUrl, ProductProfile::rasterBsb,
    DeliveryProtection::none, peruRasterCatalogueBytes, 128ULL << 20, 2,
    readPeruRasterCatalogue, "catalog-v1.html", ".rar", peruRasterCoverageIntersects};
constexpr ProviderDescriptor openseamap{ChartProvider::openseamap, "openseamap", "osm-vector", "OpenSeaMap community charts",
    openSeaMapProducer, openSeaMapTermsUrl, openSeaMapCatalogueUrl, ProductProfile::communityOsm,
    DeliveryProtection::none, openSeaMapCatalogueBytes, 2ULL << 30, 1, readOpenSeaMapCatalogue,
    "index-v1.json", ".pbf", openseamapCoverageIntersects};

bool safeIdentifier(std::string_view value) {
    return !value.empty() && value.size() < 128 && value.find_first_not_of(
        "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz_-") == std::string_view::npos;
}

void checkCacheDiscoveryStop(std::stop_token stop) {
    if (stop.stop_requested()) throw std::runtime_error("Cached ENC discovery canceled");
}

std::map<std::string, fs::path, std::less<>> cachedPackages(const fs::path& directory,
        std::string_view extension, std::stop_token stop) {
    std::map<std::string, fs::path, std::less<>> result;
    std::error_code error;
    for (fs::directory_iterator file(directory, error), end; !error && file != end; file.increment(error)) {
        checkCacheDiscoveryStop(stop);
        const auto& path = file->path();
        if (path.extension() != extension) continue;
        const auto id = path.stem().string();
        std::error_code status;
        if (safeIdentifier(id) && file->is_regular_file(status)) result.emplace(id, path);
    }
    return result;
}

std::shared_ptr<const ProviderCatalogue> readCatalogue(const ProviderDescriptor& provider, const fs::path& path,
                                                       std::stop_token stop) {
    auto result = std::make_shared<ProviderCatalogue>();
    for (auto& cell : provider.readCatalogue(path, stop)) {
        if (stop.stop_requested()) throw std::runtime_error("Chart catalogue read canceled");
        if (cell.provider != provider.provider || !safeIdentifier(cell.cell) || !safeIdentifier(cell.packageId)) {
            throw std::runtime_error("Invalid cell or package identity in " + std::string(provider.title));
        }
        auto id = cell.id();
        if (!result->emplace(std::move(id), std::move(cell)).second) {
            throw std::runtime_error("Duplicate chart identity in " + std::string(provider.title));
        }
    }
    if (result->empty()) throw std::runtime_error("Empty " + std::string(provider.title) + " catalogue");
    return result;
}

void publishCatalogue(const ProviderDescriptor& provider, const fs::path& path, const fs::path& cache,
                      const ProviderCatalogue& catalogue, std::stop_token stop) {
    std::vector<InventoryRevision> revisions;
    revisions.reserve(catalogue.size());
    for (const auto& [id, cell] : catalogue) {
        if (stop.stop_requested()) throw std::runtime_error("Chart catalogue publication canceled");
        InventoryRevision revision;
        revision.identity = id;
        revision.cell = cell.inventoryCell(cache);
        revision.cell.fingerprint = encSourcesFingerprint({}, stop, id + '\n' + cell.packageVersion);
        revision.producer = cell.producer;
        revision.issueDate = cell.issueDate;
        revision.providerFingerprint = cell.packageVersion;
        revision.standard = provider.product;
        revision.sourceBytes = cell.packageBytes;
        revisions.push_back(std::move(revision));
    }
    InventoryStore inventory(cache / "chart-inventory.sqlite");
    inventory.replaceCatalogue(std::string(provider.id) + " provider catalogue",
                               encSourcesFingerprint({path}, stop, provider.product), revisions, stop, true);
}

} // namespace

const ProviderDescriptor& chartProvider(ChartProvider provider) {
    switch (provider) {
    case ChartProvider::noaa: return noaa;
    case ChartProvider::usace: return usace;
    case ChartProvider::elwis: return elwis;
    case ChartProvider::brasil: return brasil;
    case ChartProvider::peru: return peru;
    case ChartProvider::openseamap: return openseamap;
    default: throw std::invalid_argument("Unsupported chart provider");
    }
}

std::optional<ChartProvider> chartProviderById(std::string_view id) {
    for (const auto provider : activeChartProviders) {
        if (chartProvider(provider).id == id) return provider;
    }
    return std::nullopt;
}

bool providerCoverageIntersects(Bounds footprint, Bounds view) {
    if (footprint.east < footprint.west) footprint.east += 360.0;
    if (!footprint.valid() || !view.valid() || footprint.south >= view.north || footprint.north <= view.south) {
        return false;
    }
    const auto alignment = 360.0 * std::round((view.center().x - footprint.center().x) / 360.0);
    for (const auto shift : {alignment - 360.0, alignment, alignment + 360.0}) {
        if (footprint.west + shift < view.east && footprint.east + shift > view.west) return true;
    }
    return false;
}

std::vector<ChartProvider> chartProvidersForView(std::span<const ChartProvider> enabled,
                                                const ChartViewport& viewport) {
    const auto& area = viewport.area;
    Bounds view{area.west, area.south, area.east, area.north};
    if (view.east < view.west) view.east += 360.0;
    if (!view.valid() || viewport.maxUsageBand <= 1 || view.north - view.south > 20.0 ||
        view.east - view.west > 40.0) return {};
    std::vector<ChartProvider> result;
    for (const auto provider : enabled) {
        const auto& descriptor = chartProvider(provider);
        if (descriptor.readCatalogue && (!descriptor.overlapsCoverageHint || descriptor.overlapsCoverageHint(view))) {
            result.push_back(provider);
        }
    }
    return result;
}

std::string ProviderCell::id() const {
    return std::string(chartProvider(provider).id) + ':' + cell;
}

ChartInventoryCell ProviderCell::inventoryCell(const fs::path& cache) const {
    ChartInventoryCell result;
    result.provider = provider;
    result.source = providerPackagePath(cache, *this);
    result.cell = cell;
    result.edition = edition;
    result.update = update;
    result.usageBand = compilationScale ? chartBandForScale(compilationScale) : 6;
    result.compilationScale = compilationScale;
    result.coverage = coverage;
    return result;
}

fs::path providerPackagePath(const fs::path& cache, const ProviderCell& cell) {
    if (!safeIdentifier(cell.packageId)) throw std::invalid_argument("Invalid chart package ID");
    const auto& provider = chartProvider(cell.provider);
    const auto extension = cell.packageExtension.empty() ? provider.archiveExtension : std::string_view(cell.packageExtension);
    if (extension != provider.archiveExtension && !(cell.provider == ChartProvider::openseamap &&
            (extension == ".osm" || (cell.packageId == openSeaMapMarineWaterPackage && extension == ".zip")))) {
        throw std::invalid_argument("Invalid chart package extension");
    }
    return cache / "providers" / provider.id / "packages" / (cell.packageId + std::string(extension));
}

fs::path providerCataloguePath(const fs::path& cache, ChartProvider provider) {
    const auto& product = chartProvider(provider);
    return cache / "providers" / product.id / product.catalogueFile;
}

static std::shared_ptr<const ProviderCatalogue> openRemoteProviderCatalogue(ChartProvider provider, const fs::path& cache,
        RefreshPolicy policy, bool offline, std::stop_token stop, const ResourceManager* resources,
        bool indexCatalogue) {
    const auto& descriptor = chartProvider(provider);
    if (!descriptor.readCatalogue) throw std::invalid_argument("Provider has no shared catalogue adapter");
    const auto path = providerCataloguePath(cache, provider);
    if (offline && !fs::is_regular_file(path)) return std::make_shared<const ProviderCatalogue>();
    fs::create_directories(path.parent_path());
    const CacheLock lock(path.string() + ".lock", stop);
    std::optional<ResourceReservation> memory;
    if (resources) {
        // The Geofabrik GeoJSON builds nested coordinate arrays before OGR
        // constructs and clips the package geometries.
        const auto workspace = descriptor.catalogLimit * (provider == ChartProvider::openseamap ? 8 : 2);
        memory = resources->reserve(ResourceKind::download, workspace, stop,
                                    Priority::visibleChart, std::chrono::milliseconds(350));
        if (!memory) throw ResourcePressure("Chart catalogue memory limit");
    }
    const bool cached = fs::is_regular_file(path);
    auto status = readRefreshStatus(path);
    const bool retry = status.failure.empty() || refreshNow() - status.lastAttempt >= policy.retryAfter;
    if (!offline && retry && (!cached || status.due(policy, refreshNow()))) {
        StagedFile stage(path);
        try {
            if (downloadChartCatalogue(descriptor.catalogUrl, stage.path(), descriptor.catalogLimit, stop, path)) {
                const auto catalogue = readCatalogue(descriptor, stage.path(), stop);
                if (indexCatalogue) publishCatalogue(descriptor, stage.path(), cache, *catalogue, stop);
                commitChartDownload(stage.path(), path);
                noteRefresh(path);
                return catalogue;
            }
            noteRefresh(path);
        } catch (const std::exception& failure) {
            discardChartDownload(stage.path());
            if (stop.stop_requested()) throw;
            noteRefresh(path, failure.what());
            if (!cached) throw;
        }
    }
    if (!cached) throw std::runtime_error(std::string(descriptor.title) + " catalogue unavailable: " + status.failure);
    const auto catalogue = readCatalogue(descriptor, path, stop);
    if (!offline && indexCatalogue) publishCatalogue(descriptor, path, cache, *catalogue, stop);
    return catalogue;
}

static std::shared_ptr<ProviderCatalogue> openInstalledProviderCatalogue(ChartProvider provider, const fs::path& cache,
                                                                        std::stop_token stop) {
    auto result = std::make_shared<ProviderCatalogue>();
    const auto database = cache / "chart-inventory.sqlite";
    if (!fs::is_regular_file(database)) return result;
    const InventoryStore inventory(database);
    const bool brazil = provider == ChartProvider::brasil;
    for (auto& revision : inventory.candidates("installed", {-180, -90, 180, 90}, provider)) {
        if (stop.stop_requested()) throw std::runtime_error("Provider inventory read canceled");
        if ((brazil && !isImportedBrazilRaster(revision)) || revision.status == InventoryStatus::withdrawn ||
            revision.generationManifest.empty() || revision.generationManifest.is_absolute() ||
            !fs::is_regular_file(cache / revision.generationManifest)) continue;
        ProviderCell cell;
        cell.provider = provider;
        cell.cell = std::move(revision.cell.cell);
        cell.packageId = brazil ? cell.cell : revision.cell.source.stem().string();
        if (provider == ChartProvider::openseamap) cell.packageExtension = revision.cell.source.extension().string();
        if (!safeIdentifier(cell.cell) || !safeIdentifier(cell.packageId)) continue;
        cell.edition = std::move(revision.cell.edition);
        cell.update = std::move(revision.cell.update);
        cell.issueDate = std::move(revision.issueDate);
        cell.producer = std::move(revision.producer);
        cell.packageVersion = std::move(revision.providerFingerprint);
        cell.coverage = std::move(revision.cell.coverage);
        cell.compilationScale = revision.cell.compilationScale;
        auto id = cell.id();
        result->emplace(std::move(id), std::move(cell));
    }
    return result;
}

std::shared_ptr<ProviderCatalogue> openInstalledBrazilRasterCatalogue(const fs::path& cache, std::stop_token stop) {
    return openInstalledProviderCatalogue(ChartProvider::brasil, cache, stop);
}

std::shared_ptr<const ProviderCatalogue> openProviderDownloadCatalogue(ChartProvider provider, const fs::path& cache,
        RefreshPolicy policy, bool offline, std::stop_token stop, const ResourceManager* resources) {
    return openRemoteProviderCatalogue(provider, cache, policy, offline, stop, resources, false);
}

std::shared_ptr<const ProviderCatalogue> openProviderCatalogue(ChartProvider provider, const fs::path& cache,
        RefreshPolicy policy, bool offline, std::stop_token stop, const ResourceManager* resources) {
    const bool brazil = provider == ChartProvider::brasil;
    const bool inland = chartProvider(provider).profile == ProductProfile::inlandEnc24;
    // A viewport reuses installed OpenSeaMap data. Regional acquisitions remain
    // the headless radius operation, independent of panning or zooming.
    if (provider == ChartProvider::openseamap) return openInstalledProviderCatalogue(provider, cache, stop);
    if (!brazil && !inland) {
        return openRemoteProviderCatalogue(provider, cache, policy, offline, stop, resources, true);
    }
    auto installed = brazil || offline ? openInstalledProviderCatalogue(provider, cache, stop) : nullptr;
    try {
        const auto remote = openRemoteProviderCatalogue(provider, cache, policy, offline, stop, resources, true);
        if (!installed || installed->empty()) return remote;
        if (inland || (!offline && policy.manualSince != RefreshTime{})) {
            // Publisher metadata takes precedence over an inland fallback. A
            // manual refresh can also replace an imported sheet from CHM.
            for (const auto& [id, cell] : *remote) installed->insert_or_assign(id, cell);
        } else {
            installed->insert(remote->begin(), remote->end());
        }
    } catch (const std::exception&) {
        if (stop.stop_requested()) throw;
        if (!installed) installed = openInstalledProviderCatalogue(provider, cache, stop);
        if (installed->empty()) throw;
    }
    return installed;
}

CachedEncSources discoverCachedEncSources(const fs::path& cache, bool includeNoaa,
        std::span<const ChartProvider> providers, std::shared_ptr<const ProviderCatalogue> current,
        std::stop_token stop, const ResourceManager* resources) {
    checkCacheDiscoveryStop(stop);
    CachedEncSources result;
    auto catalogue = std::make_shared<ProviderCatalogue>();
    if (includeNoaa) {
        for (const auto& [name, path] : cachedPackages(cache / "noaa", ".zip", stop)) {
            checkCacheDiscoveryStop(stop);
            try {
                // The loader resolves the canonical uppercase archive name.
                if (normalizeNoaaCell(name) == name) result.archives.emplace(name, path);
            } catch (const std::runtime_error&) {
                // Another ZIP in this directory does not identify a NOAA cell.
            }
        }
    }
    for (const auto provider : providers) {
        checkCacheDiscoveryStop(stop);
        if (provider == ChartProvider::noaa || provider == ChartProvider::local || isRasterProvider(provider)) continue;
        const auto& descriptor = chartProvider(provider);
        auto packages = cachedPackages(cache / "providers" / descriptor.id / "packages", descriptor.archiveExtension, stop);
        if (provider == ChartProvider::openseamap) {
            for (auto& entry : cachedPackages(cache / "providers" / descriptor.id / "packages", ".osm", stop)) {
                packages.try_emplace(entry.first, std::move(entry.second));
            }
            for (const auto& [package, path] : packages) {
                checkCacheDiscoveryStop(stop);
                ProviderCell cell;
                cell.cell = cell.packageId = package;
                cell.provider = provider;
                cell.producer = descriptor.producer;
                cell.packageExtension = path.extension().string();
                const auto id = cell.id();
                result.archives.emplace(id, path);
                catalogue->try_emplace(id, std::move(cell));
            }
            continue;
        }
        if (packages.empty()) continue;
        auto metadata = current;
        if (!metadata || std::ranges::none_of(*metadata, [&](const auto& entry) { return entry.second.provider == provider; })) {
            try {
                metadata = openProviderCatalogue(provider, cache, {}, /*offline=*/true, stop, resources);
            } catch (const std::exception&) {
                checkCacheDiscoveryStop(stop);
                metadata.reset(); // A package can also be discovered from its base members.
            }
        }
        std::unordered_set<std::string> describedPackages;
        if (metadata) {
            for (const auto& [id, cell] : *metadata) {
                checkCacheDiscoveryStop(stop);
                if (cell.provider != provider) continue;
                const auto package = packages.find(cell.packageId);
                if (package == packages.end()) continue;
                result.archives.emplace(id, package->second);
                catalogue->try_emplace(id, cell);
                describedPackages.insert(cell.packageId);
            }
        }
        for (const auto& [package, path] : packages) {
            checkCacheDiscoveryStop(stop);
            // USACE packages named by the catalogue contain one cell. A waterway
            // archive can contain additional cells alongside its catalogued members.
            if (provider == ChartProvider::usace && describedPackages.contains(package)) continue;
            try {
                for (const auto& base : listEncArchiveCells(path, stop, maxChartArchiveExpandedBytes, resources)) {
                    checkCacheDiscoveryStop(stop);
                    ProviderCell cell;
                    cell.cell = base.stem().string();
                    if (!safeIdentifier(cell.cell)) continue;
                    cell.packageId = package;
                    cell.provider = provider;
                    cell.producer = descriptor.producer;
                    auto id = cell.id();
                    if (result.archives.try_emplace(id, path).second) catalogue->try_emplace(std::move(id), std::move(cell));
                }
            } catch (const std::exception& failure) {
                checkCacheDiscoveryStop(stop);
                result.errors.push_back(path.string() + ": " + failure.what());
            }
        }
    }
    std::error_code error;
    const auto database = cache / "chart-inventory.sqlite";
    if (fs::is_regular_file(database, error)) {
        const auto enabled = [&](ChartProvider provider) {
            if (provider == ChartProvider::local) return true;
            if (provider == ChartProvider::noaa) return includeNoaa;
            return !isRasterProvider(provider) && std::ranges::find(providers, provider) != providers.end();
        };
        for (auto& installed : InventoryStore(database).installedGenerations(stop)) {
            checkCacheDiscoveryStop(stop);
            if (!enabled(installed.provider) || installed.manifest.is_absolute()) continue;
            const auto manifest = cache / installed.manifest;
            if (fs::is_regular_file(manifest, error)) result.archives.try_emplace(std::move(installed.identity), manifest);
            else if (!result.archives.contains(installed.identity)) {
                result.errors.push_back(installed.identity + ": missing generation manifest " + manifest.string());
            }
        }
    }
    result.providerCatalogue = std::move(catalogue);
    return result;
}

} // namespace chart
