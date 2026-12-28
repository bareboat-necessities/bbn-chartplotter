/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "downloader/chart_provider.hpp"
#include "downloader/provider_viewport.hpp"
#include "cache/source_fingerprint.hpp"
#include "charts/pack_inventory.hpp"
#include "charts/osea_product.hpp"
#include "core/navigation.hpp"
#include "downloader/brazil_raster_catalog.hpp"
#include "downloader/downloads.hpp"
#include "downloader/enc_archive.hpp"
#include "downloader/elwis_catalog.hpp"
#include "downloader/peru_raster_catalog.hpp"
#include "downloader/osea_catalog.hpp"
#include <osea/reader.hpp>
#include "downloader/usace_catalog.hpp"
#include "legacy_cm93v2/cm93.hpp"
#include "legacy_cm93v2/grid.hpp"
#include "noaa/noaa_cell.hpp"
#include "raster/brazil_chart_inputs.hpp"
#include "scheduler/resource_manager.hpp"
#include "cache/cache_file.hpp"
#include "platform/files.hpp"
#include "cache/cache_lock.hpp"

#include <algorithm>
#include <ranges>
#include <iostream>
#include <stdexcept>
#include <unordered_set>
#ifdef __GLIBC__
#include <malloc.h>
#endif

namespace chart {
namespace {

namespace fs = std::filesystem;

constexpr ProviderDescriptor noaa{ChartProvider::noaa, "noaa", spelling(InventoryStandard::marine), "NOAA ENC",
    spelling(ChartProducer::noaa),
    "https://nauticalcharts.noaa.gov/charts/noaa-enc.html", "", ProductProfile::marineS57,
    DeliveryProtection::none, 128ULL << 20, maxEncArchiveBytes, 4, nullptr};

// The U37 catalogue covers the Mississippi basin and connected waterways.
// Allow some room around its outer cells. Only the live rectangles select ZIPs.
bool usaceRegion(Bounds view) {
    return providerCoverageIntersects({-98, 28, -78, 47}, view);
}

constexpr ProviderDescriptor usace{ChartProvider::usace, "usace", spelling(InventoryStandard::inland), "USACE Inland ENC",
    spelling(ChartProducer::usace),
    "https://ienccloud.us/ienc_s57.html",
    usaceCatalogueUrl, ProductProfile::inlandEnc24, DeliveryProtection::none,
    maxUsaceCatalogueBytes, 128ULL << 20, 2, readUsaceCatalogue, "catalog-v1.xml", ".zip", usaceRegion};

constexpr ProviderDescriptor elwis{ChartProvider::elwis, "elwis", spelling(InventoryStandard::inland), "ELWIS Inland ENC",
    elwisProducer, elwisTermsUrl, elwisCatalogueUrl, ProductProfile::inlandEnc24, DeliveryProtection::none,
    elwisCatalogueBytes, 128ULL << 20, 2, readElwisCatalogue, "catalog-v1.xml", ".zip", elwisCoverageIntersects};

constexpr ProviderDescriptor brasil{ChartProvider::brasil, "brasil", spelling(InventoryStandard::bsb), "Brazil DHN/CHM raster",
    brazilRasterProducer, "https://github.com/chartcatalogs/br_rnc_archive/releases/tag/2025-11-13", "",
    ProductProfile::rasterBsb, DeliveryProtection::none, 0, 0, 1, nullptr, "", ".zip", brazilRasterCoverageIntersects};
constexpr ProviderDescriptor peru{ChartProvider::peru, "peru", spelling(InventoryStandard::bsb), "Peru DIHIDRONAV raster",
    peruRasterProducer, peruRasterTermsUrl, peruRasterCatalogueUrl, ProductProfile::rasterBsb,
    DeliveryProtection::none, peruRasterCatalogueBytes, 128ULL << 20, 2,
    readPeruRasterCatalogue, "catalog-v1.html", ".rar", peruRasterCoverageIntersects};

// Same provider, transfer limits and cache tree. Each publisher page owns its
// validators and its withdrawals independently.
constexpr auto sehinav = [] {
    auto descriptor = peru;
    descriptor.title = "Peru SEHINAV river raster";
    descriptor.catalogUrl = sehinavCatalogueUrl;
    descriptor.catalogueFile = sehinavCatalogueFile;
    descriptor.readCatalogue = readSehinavCatalogue;
    return descriptor;
}();

// The coastal plan envelope only gates discovery. The grid coordinates
// of the released catalogue determine which cells actually exist.
bool oseaRegion(Bounds view) {
    return providerCoverageIntersects({-45, 15, 75, 75}, view) ||
           providerCoverageIntersects({90, -60, 180, 0}, view) ||
           providerCoverageIntersects({120, 15, 165, 60}, view);
}

constexpr ProviderDescriptor openseamap{ChartProvider::openseamap, "openseamap", oseaProduct,
    "OpenSeaMap community tiles (evaluation only)", spelling(osea::Producer::OpenStreetMap),
    "https://www.openstreetmap.org/copyright", oseaCatalogUrl, ProductProfile::osea, DeliveryProtection::none,
    32ULL << 20, 128ULL << 20, 2, readOseaCatalogue, "europe-catalog-v7.json.zst", ".pack", oseaRegion};

// Only cells that the user imported. There is no publisher to ask.
constexpr ProviderDescriptor legacyCm93{ChartProvider::cm93, "cm93", spelling(InventoryStandard::cm93),
    "CM93 v2 (imported files)", spelling(ChartProducer::cm93), "", "", ProductProfile::cm93, DeliveryProtection::none,
    128ULL << 20, 0, 1, readCm93Catalogue, "catalog-v1.json", ".cm93"};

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

std::shared_ptr<ProviderCatalogue> readCatalogue(const ProviderDescriptor& provider, const fs::path& path,
                                                 std::stop_token stop) {
    auto result = std::make_shared<ProviderCatalogue>();
    auto cells = provider.readCatalogue(path, stop);
    if (provider.provider == ChartProvider::openseamap) {
        const auto prefix = provider.catalogUrl.substr(0, provider.catalogUrl.find("-catalog-v7/"));
        for (const auto& cell : cells) {
            if (!cell.downloadUrl().starts_with(prefix))
                throw std::runtime_error("Wrong regional OSEA pack in " + std::string(provider.title));
        }
    }
    result->reserve(cells.size());
    for (auto& cell : cells) {
        if (stop.stop_requested()) throw std::runtime_error("Chart catalogue read canceled");
        if (cell.provider != provider.provider || !safeIdentifier(cell.cell) || !safeIdentifier(cell.archiveId())) {
            throw std::runtime_error("Invalid cell or package identity in " + std::string(provider.title));
        }
        auto id = cell.id();
        if (!result->emplace(std::move(id), std::move(cell)).second) {
            throw std::runtime_error("Duplicate chart identity in " + std::string(provider.title));
        }
    }
    if (result->empty()) throw std::runtime_error("Empty " + std::string(provider.title) + " catalogue");
#ifdef __GLIBC__
    // The Europe catalogue has tens of thousands of slices. Release idle
    // parser pages once per large import before building the symbol atlas.
    if (provider.provider == ChartProvider::openseamap && cells.size() >= 4096) {
        std::vector<ProviderCell>().swap(cells);
        malloc_trim(0);
    }
#endif
    return result;
}

void publishCatalogue(const ProviderDescriptor& provider, const fs::path& path, const fs::path& cache,
                      const ProviderCatalogue& catalogue, std::stop_token stop) {
    InventoryStore inventory(cache / "chart-inventory.sqlite");
    const auto collection = provider.catalogueFile == sehinavCatalogueFile
        ? "peru SEHINAV catalogue" : std::string(provider.id) + " provider catalogue";
    inventory.refreshCatalogue(collection,
                               fingerprintSources({path}, stop, provider.product), [&] {
        std::vector<InventoryRevision> revisions;
        revisions.reserve(catalogue.size());
        for (const auto& [id, cell] : catalogue) {
            if (stop.stop_requested()) throw std::runtime_error("Chart catalogue publication canceled");
            InventoryRevision revision;
            revision.identity = id;
            revision.cell = cell.inventoryCell(cache);
            revision.providerFingerprint = cell.version();
            revision.cell.fingerprint = fingerprintSources({}, stop, id + '\n' + revision.providerFingerprint);
            revision.producer = cell.producer;
            revision.standard = provider.product;
            revision.sourceBytes = cell.downloadBytes();
            revisions.push_back(std::move(revision));
        }
        return revisions;
    }, stop, true);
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
    case ChartProvider::cm93: return legacyCm93;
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

// Sparse Peruvian sheets also need to be discoverable at regional zooms.
static bool allowRasters(const ChartViewport& viewport, Bounds view) {
    if (viewport.view && viewport.logicalSize) return !usesWorldOverview(*viewport.view, *viewport.logicalSize);
    return view.east - view.west < 180.0;
}

std::vector<ChartProvider> chartProvidersForView(std::span<const ChartProvider> enabled,
                                                const ChartViewport& viewport) {
    const auto& area = viewport.area;
    Bounds view{area.west, area.south, area.east, area.north};
    if (view.east < view.west) view.east += 360.0;
    if (!view.valid() || view.east - view.west >= 300.0) return {};
    const auto width = view.east - view.west, height = view.north - view.south;
    std::vector<ChartProvider> result;
    for (const auto provider : enabled) {
        const auto& descriptor = chartProvider(provider);
        if (isRasterProvider(provider)) {
            if (!allowRasters(viewport, view)) continue;
        } else if (isInlandProvider(provider)) {
            // A fitted country view often uses Overview, even on a large
            // display. Discover the packages before admitting river meshes.
            const double span = provider == ChartProvider::usace ? 40.0 : 20.0;
            if (height > span || width > 2 * span) continue;
        } else if (viewport.maxUsageBand > 2 && (height > 20.0 || width > 40.0)) {
            continue;
        }
        if (descriptor.hasCatalogue() && (!descriptor.overlapsCoverageHint || descriptor.overlapsCoverageHint(view))) {
            result.push_back(provider);
        }
    }
    return result;
}

bool usesInlandOverview(const ChartViewport& viewport) {
    const auto& area = viewport.area;
    const auto width = area.east - area.west + (area.east < area.west ? 360 : 0);
    return viewport.maxUsageBand <= 1 || area.north - area.south > 5 || width > 12;
}

// CM93 can cover the world at eight scales. Keep the bands of the view, and
// finer cells only while a few of them fill it. They cover gaps in the others.
enum class Cm93Use { none, chart, pianoOnly };

static Cm93Use cm93Use(const ProviderCell& cell, const ChartViewport& viewport, Bounds view, Bounds vicinity) {
    const auto reaches = [&](Bounds area) {
        return std::ranges::any_of(cell.coverage, [&](Bounds box) { return providerCoverageIntersects(box, area); });
    };
    const auto* scale = cm93::cellScale(cell.cell);
    if (!scale) return Cm93Use::none;
    const auto width = view.east - view.west;
    if (cell.usage <= viewport.maxUsageBand) {
        constexpr double smallestShare = 1.0 / 16;
        return scale->cellSize >= width * smallestShare && reaches(vicinity) ? Cm93Use::chart : Cm93Use::none;
    }
    constexpr double gapShare = 1.0 / 8;
    if (scale->cellSize >= width * gapShare && reaches(view)) return Cm93Use::chart;
    if (!viewport.quilt || !viewport.center) return Cm93Use::none;
    const auto [longitude, latitude] = *viewport.center;
    return reaches({longitude - 1e-6, latitude - 1e-6, longitude + 1e-6, latitude + 1e-6}) ? Cm93Use::pianoOnly : Cm93Use::none;
}

static void appendCandidates(std::vector<ChartInventoryCell>& cells, const auto& candidates,
                             const fs::path& cache, const ChartViewport& viewport,
                             ChartProviderSelection providers) {
    const auto& area = viewport.area;
    Bounds view{area.west, area.south, area.east, area.north};
    if (view.east < view.west) view.east += 360;
    const bool rasters = allowRasters(viewport, view);
    // Admit the next screen of Brazilian metadata. Selection still clips
    // visible sheets to the camera and read-ahead to the configured radius.
    const double width = view.east - view.west, height = view.north - view.south;
    const Bounds vicinity{view.west - width, view.south - height, view.east + width, view.north + height};
    for (const auto& cell : candidates) {
        if (!providers.contains(cell.provider)) continue;
        if (cell.provider == ChartProvider::cm93) {
            const auto use = cm93Use(cell, viewport, view, vicinity);
            if (use != Cm93Use::none) cells.emplace_back(cell.inventoryCell(cache)).pianoOnly = use == Cm93Use::pianoOnly;
            continue;
        }
        // A 200 NM prefetch circle can contain thousands of quarter-degree
        // tiles. Limit community work to the view and symbols reaching it.
        if (cell.provider == ChartProvider::openseamap) {
            if (!cell.osea || view.east - view.west >= 300.0 ||
                cell.usage != oseaViewportBand(viewport.maxUsageBand)) continue;
            if (!providerCoverageIntersects(cell.coverage.front(), view) &&
                !providerCoverageIntersects(cell.osea->display, view)) continue;
        } else if (isRasterProvider(cell.provider)) {
            if (!rasters) continue;
            // Keep Peru's sparse index available to the radius search.
            // Only the selected sheets are downloaded and prepared.
            if (cell.provider == ChartProvider::brasil && std::ranges::none_of(cell.coverage, [&](Bounds box) {
                return providerCoverageIntersects(box, vicinity);
            })) continue;
        } else if (viewport.maxUsageBand <= 1 || view.north - view.south > 20.0) {
            // The overview download queue works directly from package
            // footprints. Do not make every member a foreground chart.
            continue;
        }
        auto& item = cells.emplace_back(cell.inventoryCell(cache));
        if (cell.osea && !providerCoverageIntersects(item.coverage.front(), view)) {
            item.coverage = {cell.osea->display};
            item.symbolReachOnly = true;
        }
    }
}

// The other bands of the viewport. Broader charts fill places where the current
// band has no published tile. Finer ones only appear in the chart piano.
// The five logical views have independent IDs even when they share pack bytes.
// Probe the validated grid directly so panning never scans the other bands.
static void appendOtherOseaBands(std::vector<ChartInventoryCell>& cells, const ProviderCatalogue& catalogue,
                                 const fs::path& cache, const ChartViewport& viewport,
                                 ChartProviderSelection providers) {
    if (!providers.contains(ChartProvider::openseamap)) return;
    const auto& area = viewport.area;
    const double east = area.east + (area.east < area.west ? 360 : 0);
    if (!(east - area.west < 300)) return;
    const auto find = [&](unsigned band, long column, long row) -> const ProviderCell* {
        const auto step = osea::bands[band - 1].step;
        const auto origin = [step](long index) {
            return std::to_string(static_cast<int>(static_cast<double>(index) * step * 1e7));
        };
        const auto it = catalogue.find("openseamap:b" + std::to_string(band) + "_" + origin(column) + "_" + origin(row));
        return it == catalogue.end() || !it->second.osea ? nullptr : &it->second;
    };
    const auto index = [](unsigned band, double coordinate) {
        return static_cast<long>(std::floor(coordinate / osea::bands[band - 1].step));
    };
    const auto current = oseaViewportBand(viewport.maxUsageBand);
    for (unsigned band = 1; band < current; ++band) {
        const auto turn = std::lround(360 / osea::bands[band - 1].step);
        for (auto x = index(band, area.west); x <= index(band, east); ++x) {
            const auto column = x >= turn / 2 ? x - turn : x;
            for (auto row = index(band, area.south); row <= index(band, area.north); ++row) {
                if (const auto* cell = find(band, column, row)) cells.emplace_back(cell->inventoryCell(cache));
            }
        }
    }
    if (!viewport.quilt || !viewport.center) return;
    const auto [lon, lat] = *viewport.center;
    if (!(lon >= -180 && lon <= 180 && lat >= -90 && lat <= 90)) return;
    for (unsigned band = current + 1; band <= osea::bands.size(); ++band) {
        if (const auto* cell = find(band, index(band, lon), index(band, lat))) {
            cells.emplace_back(cell->inventoryCell(cache)).pianoOnly = true;
        }
    }
}

void appendViewportCells(std::vector<ChartInventoryCell>& cells, const ProviderCatalogue& catalogue,
                         const fs::path& cache, const ChartViewport& viewport,
                         ChartProviderSelection providers) {
    appendCandidates(cells, std::views::values(catalogue), cache, viewport, providers);
    appendOtherOseaBands(cells, catalogue, cache, viewport, providers);
}

void ProviderViewportIndex::append(std::vector<ChartInventoryCell>& cells,
                                   const std::shared_ptr<const ProviderCatalogue>& catalogue,
                                   const fs::path& cache, const ChartViewport& viewport,
                                   ChartProviderSelection providers) {
    if (!catalogue) return;
    const auto band = viewport.maxUsageBand;
    if (!band || band > bands_.size()) return appendViewportCells(cells, *catalogue, cache, viewport, providers);
    if (indexed_.lock() != catalogue) {
        indexed_.reset();
        for (auto& bucket : bands_) bucket.clear();
        for (const auto& [id, cell] : *catalogue) {
            for (unsigned i = 0; i < bands_.size(); ++i) {
                // Keep official and raster sheets in their normal buckets.
                if (cell.provider != ChartProvider::openseamap ||
                    (cell.osea && cell.usage == oseaViewportBand(i + 1))) {
                    bands_[i].push_back(&cell);
                }
            }
        }
        indexed_ = catalogue;
    }
    const auto candidates = bands_[band - 1] | std::views::transform([](const auto* cell) -> const auto& {
        return *cell;
    });
    appendCandidates(cells, candidates, cache, viewport, providers);
    appendOtherOseaBands(cells, *catalogue, cache, viewport, providers);
}

std::string ProviderCell::id() const {
    return std::string(chartProvider(provider).id) + ':' + cell;
}

fs::path ProviderCell::sourcePath(const fs::path& cache) const {
    auto path = providerPackagePath(cache, *this);
    std::error_code ignored;
    if (snapshotOnly() && !fs::is_regular_file(path, ignored)) return brazilRasterSnapshotPath(cache);
    return path;
}

ChartInventoryCell ProviderCell::inventoryCell(const fs::path& cache) const {
    ChartInventoryCell result;
    result.provider = provider;
    result.source = sourcePath(cache);
    result.oseaSlice = osea;
    result.cachedParts = packageSource == PackageSource::brazilBlocks;
    result.cell = cell;
    result.edition = edition;
    result.update = update;
    result.issueDate = issueDate;
    result.usageBand = provider == ChartProvider::cm93 ? usage : compilationScale ? chartBandForScale(compilationScale) : 6;
    result.compilationScale = compilationScale;
    result.coverage = coverage;
    return result;
}

fs::path providerPackagePath(const fs::path& cache, const ProviderCell& cell) {
    if (!safeIdentifier(cell.archiveId())) throw std::invalid_argument("Invalid chart package ID");
    const auto& provider = chartProvider(cell.provider);
    return cache / "providers" / provider.id / "packages" / (cell.archiveId() + std::string(provider.archiveExtension));
}

fs::path providerCellLockPath(const fs::path& package, const ProviderCell& cell) {
    if (!safeIdentifier(cell.cell)) throw std::invalid_argument("Invalid chart cell ID");
    // The package directory scopes the cell to its provider. Keep the colon
    // in the logical ID out of filenames on every platform.
    return package.parent_path() / (cell.cell + ".cell.lock");
}

fs::path providerCataloguePath(const fs::path& cache, ChartProvider provider) {
    if (provider == ChartProvider::brasil) return brazilRasterSnapshotPath(cache);
    const auto& product = chartProvider(provider);
    return cache / "providers" / product.id / product.catalogueFile;
}

static std::shared_ptr<ProviderCatalogue> openRemoteProviderCatalogue(const ProviderDescriptor& descriptor, const fs::path& cache,
        RefreshPolicy policy, bool offline, std::stop_token stop, const ResourceManager* resources,
        bool indexCatalogue) {
    const auto provider = descriptor.provider;
    if (!descriptor.readCatalogue) throw std::invalid_argument("Provider has no shared catalogue adapter");
    const auto path = cache / "providers" / descriptor.id / descriptor.catalogueFile;
    if (offline && !fs::is_regular_file(path)) return std::make_shared<ProviderCatalogue>();
    fs::create_directories(path.parent_path());
    const CacheLock lock(path.string() + ".lock", stop);
    std::optional<ResourceReservation> memory;
    const auto reserveCatalogue = [&](std::uint64_t bytes) {
        if (!resources) return;
        memory.reset();
        memory = resources->reserve(ResourceKind::download, bytes, stop,
                                    Priority::visibleChart, std::chrono::milliseconds(350));
        if (!memory) throw ResourcePressure("Chart catalogue memory limit");
    };
    const auto read = [&](const fs::path& file) {
        // The 32 MiB OSEA limit is a transfer ceiling. A small release
        // must remain usable on boards with a 32 MiB preparation budget.
        if (provider == ChartProvider::openseamap) {
            const auto size = std::min<std::uint64_t>(fs::file_size(file), descriptor.catalogLimit);
            reserveCatalogue(std::max<std::uint64_t>(256 * 1024, size * 6));
        }
        return readCatalogue(descriptor, file, stop);
    };
    reserveCatalogue(provider == ChartProvider::openseamap ? 256 * 1024 : descriptor.catalogLimit * 2);
    const bool cached = fs::is_regular_file(path);
    auto status = readRefreshStatus(path);
    const bool retry = status.failure.empty() || refreshNow() - status.lastAttempt >= policy.retryAfter;
    if (!offline && retry && (!cached || status.due(policy, refreshNow()))) {
        StagedFile stage(path);
        try {
            if (downloadChartCatalogue(descriptor.catalogUrl, stage.path(), descriptor.catalogLimit, stop, path)) {
                const auto catalogue = read(stage.path());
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
    const auto catalogue = read(path);
    if (!offline && indexCatalogue) publishCatalogue(descriptor, path, cache, *catalogue, stop);
    return catalogue;
}

static std::shared_ptr<ProviderCatalogue> openInstalledProviderCatalogue(ChartProvider provider, const fs::path& cache,
                                                                        std::stop_token stop) {
    auto result = std::make_shared<ProviderCatalogue>();
    const bool brazil = provider == ChartProvider::brasil;
    std::vector<fs::path> roots{cache};
    if (isRasterProvider(provider)) {
        for (const auto& path : chartPackRoots()) {
            if (path.parent_path().filename() == (brazil ? "brazil-raster" : "peru-raster")) roots.push_back(path);
        }
    }
    for (const auto& directory : roots) {
        const auto path = directory / "chart-inventory.sqlite";
        if (!fs::is_regular_file(path)) continue;
        const InventoryStore inventory(path, directory != cache);
        for (auto& revision : inventory.candidates("installed", {-180, -90, 180, 90}, provider,
                                                    InventoryCoverage::bounds)) {
            if (stop.stop_requested()) throw std::runtime_error("Provider inventory read canceled");
            if (revision.status == InventoryStatus::withdrawn ||
                revision.generationManifest.empty() || revision.generationManifest.is_absolute() ||
                !fs::is_regular_file(directory / revision.generationManifest)) continue;
            ProviderCell cell;
            cell.provider = provider;
            cell.cell = std::move(revision.cell.cell);
            cell.packageId = brazil ? cell.cell : revision.cell.source.stem().string();
            if (!safeIdentifier(cell.cell) || !safeIdentifier(cell.archiveId())) continue;
            cell.edition = std::move(revision.cell.edition);
            cell.update = std::move(revision.cell.update);
            cell.issueDate = std::move(revision.cell.issueDate);
            cell.producer = std::move(revision.producer);
            cell.packageVersion = std::move(revision.providerFingerprint);
            cell.coverage = std::move(revision.cell.coverage);
            cell.compilationScale = revision.cell.compilationScale;
            auto id = cell.id();
            result->emplace(std::move(id), std::move(cell));
        }
    }
    return result;
}

std::shared_ptr<ProviderCatalogue> openInstalledBrazilRasterCatalogue(const fs::path& cache, std::stop_token stop) {
    return openInstalledProviderCatalogue(ChartProvider::brasil, cache, stop);
}

static void addBrazilRasterSources(ProviderCatalogue& catalogue, const fs::path& cache, bool includeSnapshot,
                                   std::stop_token stop) {
    checkCacheDiscoveryStop(stop);
    // Keep installed generations first, then individual packages already on
    // disk. Never advertise a publisher-only chart that would need a transfer.
    for (const auto& [number, path] : cachedPackages(cache / "providers/brasil/packages", ".zip", stop)) {
        addCachedBrazilRasterPackage(catalogue, number);
    }
    if (includeSnapshot) {
        addBrazilRasterSnapshotCoverage(catalogue);
    } else {
        const BrazilRasterAvailability local(cache);
        if (local.any()) addBrazilRasterSnapshotCoverage(catalogue, &local);
    }
}

static std::shared_ptr<ProviderCatalogue> openPeruCatalogue(const fs::path& cache, RefreshPolicy policy,
        bool offline, std::stop_token stop, const ResourceManager* resources, bool forDownload) {
    auto result = openInstalledProviderCatalogue(ChartProvider::peru, cache, stop);
    for (auto& cell : cachedPeruRasterPackages(cache, stop)) {
        // Local copies of withdrawn sheets remain usable but cannot trigger a
        // repair or refresh from a URL no longer advertised by its publisher.
        cell.packageSource = PackageSource::cachedArchive;
        cell.packageUrl.clear();
        auto id = cell.id();
        result->try_emplace(std::move(id), std::move(cell));
    }

    const auto append = [&](const ProviderDescriptor& source) {
        const auto path = cache / "providers" / source.id / source.catalogueFile;
        const bool refresh = !offline && (policy.manualSince != RefreshTime{} || policy.maxAge.count() > 0);
        // A cold viewer can start directly from the verified KAP index. A
        // saved national page has no authority over the SEHINAV rows or vice versa.
        if (refresh || fs::is_regular_file(path)) {
            try {
                auto listed = openRemoteProviderCatalogue(source, cache, policy, offline, stop, resources, !forDownload);
                for (auto& [id, cell] : *listed) result->insert_or_assign(id, std::move(cell));
                return;
            } catch (const std::exception& error) {
                if (stop.stop_requested()) throw;
                std::clog << source.title << ": " << error.what() << " (using verified footprints)\n";
            }
        }
        for (const auto& cell : peruRasterSheets()) {
            if (stop.stop_requested()) throw std::runtime_error("Peru catalogue read canceled");
            const bool river = cell.cell.find('-') != std::string::npos;
            if (river == (source.catalogueFile == sehinavCatalogueFile)) result->insert_or_assign(cell.id(), cell);
        }
    };
    if (!offline || forDownload) {
        append(peru);
        append(sehinav);
    }
    if (result->contains("peru:4101")) {
        std::erase_if(*result, [](const auto& entry) { return entry.first.starts_with("peru:4101-"); });
    }
    return result;
}

static std::shared_ptr<ProviderCatalogue> openImportedCatalogue(ChartProvider provider, const fs::path& cache,
                                                                std::stop_token stop) {
    const auto path = providerCataloguePath(cache, provider);
    if (!fs::is_regular_file(path)) return std::make_shared<ProviderCatalogue>();
    return readCatalogue(chartProvider(provider), path, stop);
}

void indexProviderCatalogue(ChartProvider provider, const fs::path& cache, std::stop_token stop) {
    const auto path = providerCataloguePath(cache, provider);
    publishCatalogue(chartProvider(provider), path, cache, *openImportedCatalogue(provider, cache, stop), stop);
}

ProviderDescriptor oseaProvider(OseaRegion region) {
    auto descriptor = openseamap;
    switch (region) {
    case OseaRegion::europe:
        descriptor.title = "OSEA Europe";
        descriptor.overlapsCoverageHint = [](Bounds area) { return providerCoverageIntersects({-45, 15, 75, 75}, area); };
        break;
    case OseaRegion::australia:
        descriptor.title = "OSEA Australia";
        descriptor.overlapsCoverageHint = [](Bounds area) { return providerCoverageIntersects({90, -60, 180, 0}, area); };
        descriptor.catalogUrl = "https://github.com/bareboat-necessities/osm-chart-tiles/releases/download/tiles-australia-catalog-v7/charts.json.zst";
        descriptor.catalogueFile = "australia-catalog-v7.json.zst";
        break;
    case OseaRegion::japan:
        descriptor.title = "OSEA Japan";
        descriptor.overlapsCoverageHint = [](Bounds area) { return providerCoverageIntersects({120, 15, 165, 60}, area); };
        descriptor.catalogUrl = "https://github.com/bareboat-necessities/osm-chart-tiles/releases/download/tiles-japan-catalog-v7/charts.json.zst";
        descriptor.catalogueFile = "japan-catalog-v7.json.zst";
        break;
    }
    return descriptor;
}

fs::path oseaCataloguePath(const fs::path& cache, OseaRegion region) {
    return cache / "providers" / openseamap.id / oseaProvider(region).catalogueFile;
}

static std::shared_ptr<ProviderCatalogue> readOseaRegion(OseaRegion region, const fs::path& cache,
        RefreshPolicy policy, bool offline, std::stop_token stop, const ResourceManager* resources, bool forDownload) {
    // Preserve the upstream grid, logical bands and display envelopes. A
    // catalogue describes the region, availability comes from installed heads.
    const auto descriptor = oseaProvider(region);
    // A mounted snapshot can restore the display, but cannot establish that
    // an online radius or whole-region download is complete.
    if (forDownload && !offline)
        return openRemoteProviderCatalogue(descriptor, cache, policy, false, stop, resources, false);
    std::exception_ptr failure;
    const auto read = [&](auto load) -> std::shared_ptr<ProviderCatalogue> {
        try {
            return load();
        } catch (const ResourcePressure&) {
            throw;
        } catch (const std::bad_alloc&) {
            throw;
        } catch (const std::exception&) {
            if (stop.stop_requested()) throw;
            failure = std::current_exception();
            return {};
        }
    };
    auto catalogue = read([&] {
        return openRemoteProviderCatalogue(descriptor, cache, policy, offline, stop, resources, false);
    });
    if (!offline && catalogue) return catalogue;
    // A missing, stale or damaged cache or a failed online refresh must not
    // hide installed charts. Each pack has the regional grid, so read it once.
    for (const auto& root : vectorPackRoots("osea-")) {
        const auto path = oseaCataloguePath(root, region);
        if (!fs::is_regular_file(path)) continue;
        auto packed = read([&] { return readCatalogue(descriptor, path, stop); });
        if (!packed) continue;
        if (!catalogue || catalogue->empty()) return packed;
        catalogue->merge(*packed); // Keep independent local versions on ties.
        return catalogue;
    }
    if (failure && (!catalogue || catalogue->empty())) std::rethrow_exception(failure);
    return catalogue;
}

std::shared_ptr<ProviderCatalogue> openOseaRegion(OseaRegion region, const fs::path& cache,
        RefreshPolicy policy, bool offline, std::stop_token stop, const ResourceManager* resources) {
    return readOseaRegion(region, cache, policy, offline, stop, resources, true);
}

// Regional catalogs have disjoint 15-degree squares and independent refresh
// state. A missing region should not hide other installed charts.
static std::shared_ptr<ProviderCatalogue> readOseaRegions(const fs::path& cache, RefreshPolicy policy,
        bool offline, std::stop_token stop, const ResourceManager* resources, const ProviderCatalogue* previous,
        bool forDownload) {
    auto result = std::make_shared<ProviderCatalogue>();
    std::exception_ptr failure;
    for (const auto region : oseaRegions) {
        try {
            auto catalogue = readOseaRegion(region, cache, policy, offline, stop, resources, forDownload);
            if (!offline || !catalogue->empty()) {
                result->merge(*catalogue);
                continue;
            }
        } catch (const std::exception&) {
            if (stop.stop_requested()) throw;
            failure = std::current_exception();
        }
        // Offline discovery returns an empty catalogue for a missing file.
        // Keep the last verified rows for that region just as on a read error.
        if (!previous) continue;
        const auto descriptor = oseaProvider(region);
        const auto prefix = descriptor.catalogUrl.substr(0, descriptor.catalogUrl.find("-catalog-v7/"));
        for (const auto& [id, cell] : *previous) {
            if (stop.stop_requested()) throw std::runtime_error("Chart catalogue read canceled");
            if (cell.provider == ChartProvider::openseamap && cell.downloadUrl().starts_with(prefix))
                result->emplace(id, cell);
        }
    }
    if (result->empty() && failure) std::rethrow_exception(failure);
    return result;
}

std::shared_ptr<ProviderCatalogue> openOseaRegions(const fs::path& cache, RefreshPolicy policy,
        bool offline, std::stop_token stop, const ResourceManager* resources, const ProviderCatalogue* previous) {
    return readOseaRegions(cache, policy, offline, stop, resources, previous, false);
}

std::shared_ptr<ProviderCatalogue> openProviderDownloadCatalogue(ChartProvider provider, const fs::path& cache,
        RefreshPolicy policy, bool offline, std::stop_token stop, const ResourceManager* resources) {
    if (provider == ChartProvider::brasil) {
        auto catalogue = std::make_shared<ProviderCatalogue>();
        addBrazilRasterSources(*catalogue, cache, true, stop);
        return catalogue;
    }
    if (provider == ChartProvider::openseamap) return readOseaRegions(cache, policy, offline, stop, resources, nullptr, true);
    if (provider == ChartProvider::peru) return openPeruCatalogue(cache, policy, offline, stop, resources, true);
    if (provider == ChartProvider::cm93) return openImportedCatalogue(provider, cache, stop);
    return openRemoteProviderCatalogue(chartProvider(provider), cache, policy, offline, stop, resources, false);
}

std::shared_ptr<ProviderCatalogue> openProviderCatalogue(ChartProvider provider, const fs::path& cache,
        RefreshPolicy policy, bool offline, std::stop_token stop, const ResourceManager* resources) {
    if (provider == ChartProvider::brasil) {
        checkCacheDiscoveryStop(stop);
        auto installed = openInstalledBrazilRasterCatalogue(cache, stop);
        addBrazilRasterSources(*installed, cache, !offline, stop);
        return installed;
    }
    if (provider == ChartProvider::peru) return openPeruCatalogue(cache, policy, offline, stop, resources, false);
    if (provider == ChartProvider::cm93) return openImportedCatalogue(provider, cache, stop);
    if (provider == ChartProvider::openseamap) return openOseaRegions(cache, policy, offline, stop, resources);
    const bool installedFallback = chartProvider(provider).profile == ProductProfile::inlandEnc24;
    if (!installedFallback) {
        return openRemoteProviderCatalogue(chartProvider(provider), cache, policy, offline, stop, resources, true);
    }
    auto installed = offline ? openInstalledProviderCatalogue(provider, cache, stop) : nullptr;
    try {
        const auto remote = openRemoteProviderCatalogue(chartProvider(provider), cache, policy, offline, stop, resources, true);
        if (!installed || installed->empty()) return remote;
        remote->merge(*installed);
        return remote;
    } catch (const std::exception&) {
        if (stop.stop_requested()) throw;
        if (!installed) installed = openInstalledProviderCatalogue(provider, cache, stop);
        if (installed->empty()) throw;
    }
    return installed;
}

std::map<std::string, fs::path, std::less<>> cachedProviderPackages(
        const fs::path& cache, ChartProvider provider, std::stop_token stop) {
    const auto& descriptor = chartProvider(provider);
    return cachedPackages(cache / "providers" / descriptor.id / "packages", descriptor.archiveExtension, stop);
}

CachedEncSources discoverCachedEncSources(const fs::path& cache, bool includeNoaa,
        std::span<const ChartProvider> providers, std::shared_ptr<const ProviderCatalogue> current,
        std::stop_token stop, const ResourceManager* resources, bool includeLocal) {
    checkCacheDiscoveryStop(stop);
    CachedEncSources result;
    bool unmatchedOseaPacks = false;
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
        auto packages = cachedProviderPackages(cache, provider, stop);
        std::unordered_set<std::string> partial;
        if (provider == ChartProvider::openseamap) {
            const auto directory = cache / "providers" / descriptor.id / "packages";
            std::error_code error;
            for (fs::directory_iterator it(directory,error), end; !error && it!=end; it.increment(error)) {
                checkCacheDiscoveryStop(stop);
                const auto& file = it->path();
                if (file.extension() != ".ranges" || file.stem().extension() != descriptor.archiveExtension) continue;
                partial.insert(file.stem().stem().string());
            }
        }
        if (packages.empty() && partial.empty()) continue;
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
                const auto package = packages.find(cell.archiveId());
                if (package == packages.end()) {
                    if (!cell.osea || !partial.contains(cell.archiveId())) continue;
                    const auto pack = providerPackagePath(cache, cell);
                    const CacheLock lock(pack.string() + ".lock", stop, LOCK_SH);
                    // A downloader may have promoted the pack since discovery.
                    if (fs::is_regular_file(pack)) result.archives.emplace(id, pack);
                    else if (cachedOseaSlice(pack, cell, stop)) result.archives.emplace(id, pack.string() + ".ranges");
                    else continue;
                } else result.archives.emplace(id, package->second);
                catalogue->try_emplace(id, cell);
                describedPackages.insert(cell.archiveId());
            }
        }
        // Only the catalog identifies live slices. A retained pack may
        // contain superseded bytes that must never be rediscovered.
        if (provider == ChartProvider::openseamap) {
            unmatchedOseaPacks = describedPackages.empty();
            continue;
        }
        if (provider == ChartProvider::cm93) continue; // The import lists all of its packages.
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
    bool obsoleteOsea = false;
    if (fs::is_regular_file(database, error)) {
        const auto enabled = [&](ChartProvider provider) {
            if (provider == ChartProvider::local) return includeLocal;
            if (provider == ChartProvider::noaa) return includeNoaa;
            return !isRasterProvider(provider) && std::ranges::find(providers, provider) != providers.end();
        };
        for (auto& installed : InventoryStore(database).installedGenerations(stop, &obsoleteOsea)) {
            checkCacheDiscoveryStop(stop);
            if (!enabled(installed.provider) || installed.manifest.is_absolute()) continue;
            // A present archive takes precedence. Avoid a manifest stat per
            // installed cell in a downloaded regional collection.
            if (result.archives.contains(installed.identity)) continue;
            const auto manifest = cache / installed.manifest;
            if (fs::is_regular_file(manifest, error)) result.archives.try_emplace(std::move(installed.identity), manifest);
            else {
                result.errors.push_back(installed.identity + ": missing generation manifest " + manifest.string());
            }
        }
    }
    if ((unmatchedOseaPacks || obsoleteOsea) &&
        std::ranges::find(providers, ChartProvider::openseamap) != providers.end() &&
        std::ranges::none_of(result.archives, [](const auto& entry) { return isCommunityChart(entry.first); })) {
        result.errors.emplace_back("No usable OpenSeaMap v7 charts in this cache. Download the required areas "
                                   "online with --chart-provider openseamap --download-radius before preparing offline.");
    }
    result.providerCatalogue = std::move(catalogue);
    return result;
}

} // namespace chart
