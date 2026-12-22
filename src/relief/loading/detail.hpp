/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "platform/files.hpp"
#include "relief/relief_loader.hpp"
#include "charts/chart_plan.hpp"
#include "core/navigation.hpp"
#include "downloader/downloads.hpp"
#include "relief/auxiliary_relief.hpp"
#include "relief/gebco_grid.hpp"
#include "relief/ibcao_relief.hpp"
#include "relief/regional_relief.hpp"
#include "relief/netcdf_extent.hpp"
#include "relief/noaa_crm_relief.hpp"
#include "relief/pacific_relief.hpp"
#include "relief/raster_sidecars.hpp"
#include "relief/relief_cache.hpp"
#include "scheduler/worker_pool.hpp"
#include "scheduler/resource_manager.hpp"
#include "terrain/regional_terrain.hpp"
#include "terrain/regional_terrain_store.hpp"
#include "terrain/terrain_source.hpp"
#include "terrain/terrain_trace.hpp"
#include "cache/cache_file.hpp"
#include "util/gdal_cancellation.hpp"
#include "util/gdal_registration.hpp"

#include <algorithm>
#include <array>
#include <cerrno>
#include <charconv>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <cstdlib>
#include <fstream>
#include <future>
#include <iterator>
#include <iostream>
#include <limits>
#include <locale>
#include <map>
#include <mutex>
#include <numbers>
#include <cpl_json.h>
#include <gdal_priv.h>
#include <geos_c.h>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string_view>
#include <system_error>
#include <thread>

#include <sys/stat.h>
#include <tuple>


namespace chart {
namespace relief_loader_detail {
namespace fs = std::filesystem;
inline constexpr double radians = std::numbers::pi / 180.0;

inline constexpr double earthRadius = 6371008.8;
inline constexpr std::size_t maxVisible = 24;
inline constexpr std::size_t terrainPrepareBatchSize = 16;
inline constexpr auto sourceRefreshInterval = std::chrono::seconds(10);
inline constexpr std::size_t maxUsgsDatumBytes = 64 * 1024;

int rasterRequestIntervals(ReliefTile tile);

double latitude(double y);

Bounds geographic(Bounds bounds);

struct TileRange {
    int minX, maxX, minY, maxY;
    [[nodiscard]] std::size_t count() const {
        return static_cast<std::size_t>(maxX - minX + 1) * (maxY - minY + 1);
    }
};

TileRange tileRange(Bounds bounds, int zoom);

inline int reliefZoom(double metersPerPixel, const auto& tileCount) {
    auto zoom = static_cast<int>(std::floor(std::clamp(
        std::log2(worldWidth / (metersPerPixel * 384)), 1.0, 18.0)));
    while (zoom > 1 && tileCount(zoom) > maxVisible) --zoom;
    return zoom;
}

std::size_t maximumTileCount(Bounds footprint, int zoom);

std::vector<ReliefTile> tilesIn(Bounds bounds, int zoom);

Bounds prefetchExtent(Point center, double angle);

double distanceRank(Bounds bounds, Point center);

double distanceRank(ReliefTile tile, Point center);

void sortByDistance(std::vector<ReliefTile>& tiles, Point center);

using Source = ReliefProvider;
inline constexpr auto sources = [] {
    std::array<Source, reliefProviderCount> result{};
    for (std::size_t index = 0; index < result.size(); ++index) result[index] = static_cast<Source>(index);
    return result;
}();

constexpr auto sourceIndex(Source source) { return static_cast<std::size_t>(source); }

bool globalSource(Source source);

ReliefTile sourceTile(Source source, ReliefTile tile);

std::string_view sourceName(Source source);

inline constexpr std::array usgsRanges{
    Bounds{-125, 23, -65, 50}, Bounds{-180, 50, -129, 72}, Bounds{171, 50, 180, 54},
    Bounds{-161, 18, -154, 23}, Bounds{-68, 17, -64, 19},
    Bounds{144, 13, 147, 21}, Bounds{-171, -15, -168, -10}
};
inline constexpr int usgsDetailZoom = 9;

int minimumSourceZoom(Source source);

// Bounding filters limit requests sent to regional servers. The respective
// catalogues and raster masks decide whether the requested crop has coverage.
bool mayCover(Source source, Bounds area);

bool admitsDownload(Source source, ReliefTile tile);

struct ReliefRequests {
    std::array<std::vector<ReliefTile>, sources.size()> tiles;
    ReliefProviderSelection capped{};
};

ReliefRequests reliefDownloadTiles(Bounds extent, Point center, ReliefProviderSelection enabled,
                                   std::optional<double> distanceLimit = {});

fs::path rawPath(const fs::path& cache, Source source, ReliefTile tile, std::string_view suffix);

enum class GridDatum { unknown, egm2008, hawaiiMsl, puertoRicoMsl };
inline constexpr std::array<std::string_view, 4> rawDatumNames{
    "unknown", "EGM2008", "NOAA_CRM_HAWAII_MSL", "NOAA_CRM_PUERTO_RICO_MSL"
};

std::optional<GridDatum> rawGridDatum(std::string_view value);

struct GridMetadata {
    GridDatum datum{};
    ReliefRasterCoverage coverage{};
    bool empty{};
};

std::optional<GridMetadata> readableRawGrid(const fs::path& path, Source source, bool netcdf,
                                         std::uint64_t bytes, bool hasSidecars, std::stop_token stop);

struct RawGrid {
    chart::platform::FileInfo info{};
    std::string sidecars;
    GridMetadata metadata{};
};

// Each provider's transfer thread remembers recent results, including broken
// entries, until the actual file changes. Panning should not rescan the grid.
class RawGridChecks {
public:
    // The viewer and offline preparation may reuse verification from a
    // previous process. Explicit raw verification always reads the grid.
    explicit RawGridChecks(bool useMemos = false) : useMemos_(useMemos) {}

    std::optional<RawGrid> inspect(const fs::path& path, Source source, bool netcdf, const fs::path& memo,
                                  std::stop_token stop);

    std::optional<RawGrid> renamed(const fs::path& path, const RawGrid& grid, bool netcdf, const fs::path& memo);

    std::optional<GebcoTypeIdentifiers> gebcoTypes(const fs::path& elevation, std::string_view heightIdentity,
                                                  std::stop_token stop);

private:
    struct Entry {
        fs::path path;
        chart::platform::FileInfo info;
        std::string sidecars;
        std::optional<GridMetadata> metadata;
    };

    struct TypeEntry {
        fs::path path;
        std::string heightIdentity;
        std::string typeIdentity;
        bool valid;
    };

    void remember(const fs::path& path, const chart::platform::FileInfo& info, const std::string& sidecars,
                  std::optional<GridMetadata> metadata);

    static std::optional<RawGrid> inspectResult(const chart::platform::FileInfo& info, const std::string& sidecars,
                                                std::optional<GridMetadata> metadata);

    static bool sameData(const chart::platform::FileInfo& a, const chart::platform::FileInfo& b) {
        return a.st_ino == b.st_ino && a.st_dev == b.st_dev && a.st_size == b.st_size &&
               a.st_mtim.tv_sec == b.st_mtim.tv_sec && a.st_mtim.tv_nsec == b.st_mtim.tv_nsec;
    }

    static bool sameFile(const chart::platform::FileInfo& a, const chart::platform::FileInfo& b) {
        return sameData(a, b) && a.st_ctim.tv_sec == b.st_ctim.tv_sec && a.st_ctim.tv_nsec == b.st_ctim.tv_nsec;
    }

    static std::string memoStamp(std::string_view identity) {
        return std::string(identity) + '\n';
    }

    static std::optional<GridMetadata> memoMetadata(const fs::path& memo, std::string_view identity);

    void storeMemo(const fs::path& memo, std::string_view identity, const RawGrid& grid) const;

    bool useMemos_;
    std::deque<Entry> entries_;
    std::deque<TypeEntry> types_;
};

fs::path rawGridMemo(const fs::path& cache, Source source, ReliefTile tile, bool netcdf);

struct RawRaster {
    fs::path path;
    RawGrid grid;
    bool substitutedGlo30{};
    [[nodiscard]] explicit operator bool() const noexcept { return !path.empty(); }
    [[nodiscard]] bool hasElevation() const noexcept { return !path.empty() && !grid.metadata.empty; }
};

RawRaster noCoverage(const fs::path& cache, Source source, ReliefTile tile);

RawRaster rememberNoCoverage(const fs::path& cache, Source source, ReliefTile tile, std::stop_token stop);

RawRaster cachedRaw(const fs::path& cache, Source source, ReliefTile tile, RawGridChecks& checks, std::stop_token stop);

std::optional<int> cacheTileIndex(const fs::path& component);

std::vector<RawRaster> cachedFinerRasters(const fs::path& cache, Source source, ReliefTile parent,
                                         RawGridChecks& checks, std::stop_token stop);

std::string reliefTileLabel(ReliefTile tile);

std::set<ReliefTile> cachedReliefTiles(const fs::path& cache, ReliefProviderSelection providers, std::stop_token stop);

std::string etopoQuery(Bounds bounds);

std::string usgsQuery(Bounds bounds);

std::string usgsDatumQuery(Bounds bounds);

fs::path datumSidecar(const fs::path& raster);

std::string fileText(const fs::path& path);

// 3DEP reports each DEM's vertical datum in its catalogue. A raster is taken
// to be in NAVD 88 only when every DEM its request could draw from says so.
std::optional<VerticalDatum> cachedUsgsDatum(const fs::path& raster);

class StagingDirectory {
public:
    explicit StagingDirectory(const fs::path& parent);
    ~StagingDirectory() {
        std::error_code error;
        fs::remove_all(path, error);
    }
    fs::path path;
};

Bounds requestBounds(ReliefTile tile, int halo = 3);

// Records which datums the 3DEP mosaic for this request uses. The raster
// itself carries no vertical datum.
std::optional<VerticalDatum> fetchUsgsDatums(const fs::path& raster, ReliefTile tile,
                                           const ReliefDownload& download, std::stop_token stop);

Bounds geographicRequest(Bounds bounds);

std::string gebcoQuery(Bounds bounds, bool typeIdentifiers = false);

inline const ReliefDownload& reliefTransport(const ReliefDownload& configured) {
    static const ReliefDownload network = downloadReliefRaster;
    return configured ? configured : network;
}

std::optional<GebcoTypeIdentifiers> fetchGebcoTypes(const fs::path& elevation, std::string_view heightIdentity,
    ReliefTile tile, const ReliefDownload& download, RawGridChecks& checks, std::stop_token stop);

std::string gmrtQuery(Bounds bounds, ReliefTile tile);

std::size_t transferMemory(Source source);

RawRaster completeCachedGlo30(const fs::path& cache, Source source, ReliefTile tile, RawGridChecks& checks,
                            const ReliefProviderSelection& enabled, std::stop_token stop);

RawRaster fetchRaw(const fs::path& cache, Source source, ReliefTile tile, const ReliefDownload& download,
                   RawGridChecks& checks, CopernicusRelief* copernicus, ReliefProviderSelection enabled,
                   std::stop_token stop, const fs::path& crmDirectory = {});
} // namespace relief_loader_detail

using namespace relief_loader_detail;



namespace relief_loader_detail {
std::optional<ReliefRaster> describeReliefRaster(Source source, RawRaster raw, RawGridChecks& checks,
                                                 std::stop_token token, std::optional<VerticalDatum> usgsDatum = {});

void downloadReliefRequests(const ReliefRequests& requests, const fs::path& cache, bool offline,
                            const ResourceManager* resources, const ReliefDownloadProgress& progress,
                            std::stop_token stop, const ReliefDownload& download, const ReliefDownload& metadata,
                            ReliefProviderSelection providers, bool packExport = false);
} // namespace relief_loader_detail



namespace relief_loader_detail {
struct ReliefCoverageTile {
    const Tile* tile;
    double shift;

    bool operator==(const ReliefCoverageTile&) const = default;
};

bool coveredByCharts(Bounds target, std::span<const ReliefCoverageTile> coverage, std::stop_token stop);
} // namespace relief_loader_detail


class ReliefLoader::Impl {
public:
    Impl(WorkerPool& preparation, fs::path cache, bool offline, bool viewportOnly, unsigned prefetchNm,
         std::function<void()> wake, ReliefRasterSource rasters, std::shared_ptr<ResourceManager> resources,
         bool cacheOnly = false);

    ~Impl() { cancel(); }

    void setCharts(std::span<const std::shared_ptr<const Chart>> charts);

    bool request(View view, Point size, Activity charts, bool enabled,
                 std::optional<std::span<const ReliefTile>> exactTiles = {});

    void requestCachedTiles(std::span<const ReliefTile> tiles) {
        request({}, {1, 1}, Activity::idle, true, tiles);
    }

    std::optional<ReliefUpdate> take() {
        const std::lock_guard lock(mutex_);
        return std::exchange(update_, std::nullopt);
    }

    std::shared_ptr<const RegionalReliefCoverage> takeTerrainInputs();

    struct Prepared {
        bool normalized{};
        bool skipped{};
        std::string status;
        bool reused{};
        bool limited{};
        RegionalTerrainTile pending{};
    };

    void wait();

    void flushInventory();

    std::vector<Prepared> prepare(std::span<const ReliefTile> ids);

    void cancel();

private:
    // The coordinator owns no CPU slot while waiting. One low priority job
    // per anchor leaves the pool free to admit foreground work between jobs.
    // A cancelled queued job must not make shutdown wait for a busy worker.
    void prepareBackground(std::stop_token stop);

    void requestCoverageProof(double viewX);

    void applyCoverageProof();

    void cancelCoverageProof();

    enum class Phase { unchecked, checking, missing, loading, done };

    struct ViewRequest {
        View view;
        Point size;
        Activity charts;
        bool enabled;
        std::uint64_t chartRevision;

        bool operator==(const ViewRequest&) const = default;
    };

    struct Part {
        Phase phase{Phase::unchecked};
        bool retry{};
        bool cachedNoCoverage{};
        bool verifiedExact{};
        bool sourceTypesPending{};
        bool resourceLimited{};
        unsigned sourceTypeAttempts{};
        std::chrono::steady_clock::time_point asked{};
        std::chrono::steady_clock::time_point nextCheck{};
        std::vector<RegionalReliefRaster> rasters;
        std::stop_source stop;
    };

    struct Tile {
        Tile(ReliefTile id, const ReliefProviderSelection& sources) : id(id) {
            for (std::size_t index = 0; index < parts.size(); ++index) {
                if (!sources[index]) parts[index].phase = Phase::done;
            }
        }

        ReliefTile id;
        bool visible{};
        bool charted{};
        bool deferred{};
        std::array<Part, reliefProviderCount> parts;
    };

    static RegionalReliefInputs inputFor(const Tile& tile);

    static Prepared prepareInput(WorldTerrainSource& world, RegionalTerrainStore& store,
                                 const RegionalReliefInputs& input, bool hadRaw, std::stop_token stop);

    bool active(const Tile& tile) const {
        const auto current = tiles_.find(tile.id);
        return current != tiles_.end() && current->second.get() == &tile;
    }

    bool ready() const;

    static bool finished(const Tile& tile);

    void refillDeferred();

    void publish();

    bool mayTransfer(const Tile& tile) const;

    bool mayProbe(const Tile& tile) const { return !viewportOnly_ || (tile.visible && shown_) || mayTransfer(tile); }

    static void stopDownloads(Tile& tile) {
        for (auto& part : tile.parts) part.stop.request_stop();
    }

    static void stopTransfers(Tile& tile) {
        for (auto& part : tile.parts) if (part.phase == Phase::loading) part.stop.request_stop();
    }

    void prioritizeVisibleTransfers() const;

    // Tiles left without a raster ask again once `retrying`. The tile asked
    // longest ago goes first, so one that keeps failing does not hold back
    // the others.
    std::shared_ptr<Tile> nextPart(std::size_t source, bool retrying) const;

    std::shared_ptr<Tile> nextGebcoTypes(std::size_t index) const;

    void skipDuplicateGlobal(Tile& tile) const;

    template<class PartOf, class Eligible>
    std::shared_ptr<Tile> nextTransfer(bool retrying, PartOf partOf, Eligible eligible) const {
        const auto now = std::chrono::steady_clock::now();
        for (const bool visible : {true, false}) {
            std::shared_ptr<Tile> next;
            std::shared_ptr<Tile> refresh;
            for (const auto& tile : ordered_) {
                if (tile->visible != visible || !mayProbe(*tile) || !eligible(*tile)) continue;
                const auto& part = partOf(*tile);
                if (part.phase == Phase::unchecked) return tile;
                if (mayTransfer(*tile) &&
                    (part.phase == Phase::missing || (retrying && part.phase == Phase::done && part.retry)) &&
                    (!next || part.asked < partOf(*next).asked)) {
                    next = tile;
                }
                if (!cacheOnly_ && visible && shown_ && part.phase == Phase::done && !part.retry &&
                    part.nextCheck <= now && (!refresh || part.nextCheck < partOf(*refresh).nextCheck)) {
                    refresh = tile;
                }
            }
            if (next) return next;
            if (refresh) return refresh;
        }
        return {};
    }

    void load(std::size_t index, std::stop_token shutdown);

    WorkerPool& preparation_;
    std::shared_ptr<ResourceManager> resources_;
    fs::path cache_;
    bool offline_;
    bool viewportOnly_;
    bool cacheOnly_;
    unsigned prefetchNm_;
    std::function<void()> wake_;
    ReliefDownload download_;
    std::chrono::steady_clock::duration rasterRetry_;
    ReliefProviderSelection enabledSources_;
    bool avoidDuplicateGlobal_;
    bool prewarmHeightfields_;
    ReliefProviderSelection readsSources_{};
    std::shared_ptr<WorldTerrainSource> world_;
    std::shared_ptr<RegionalTerrainStore> store_;
    std::unique_ptr<RegionalTerrainInventory> prewarmInventory_;
    std::set<ReliefTile> prewarmIds_;
    std::stop_source prewarmStop_;
    std::mutex mutex_;
    std::condition_variable_any changed_;
    Activity charts_{Activity::visible};
    bool shown_{};
    bool cancelled_{};
    std::uint64_t chartRevision_{};
    std::vector<std::shared_ptr<const Chart>> chartOwners_;
    std::vector<ChartTiles> coverageCharts_;
    std::vector<ReliefCoverageTile> visibleCoverage_;
    std::stop_source coverageStop_;
    std::shared_ptr<std::mutex> coverageWakeGate_{std::make_shared<std::mutex>()};
    std::optional<Scheduler::JobId> coverageJob_;
    std::shared_future<std::vector<ReliefTile>> coverageResult_;
    std::optional<ViewRequest> lastRequest_;
    std::vector<ReliefTile> ids_, visible_;
    std::set<ReliefTile> deferred_, toPrepare_;
    std::map<ReliefTile, std::shared_ptr<Tile>> tiles_;
    std::vector<std::shared_ptr<Tile>> ordered_;
    std::optional<ReliefUpdate> status_, update_;
    std::shared_ptr<const RegionalReliefCoverage> terrainInputs_;
    bool terrainInputsDirty_{};
    std::size_t normalized_{};
    std::jthread background_;
    std::array<std::jthread, sources.size()> downloaders_;
};

} // namespace chart
