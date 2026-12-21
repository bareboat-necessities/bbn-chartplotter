/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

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
namespace {

namespace fs = std::filesystem;
constexpr double radians = std::numbers::pi / 180.0;

constexpr double earthRadius = 6371008.8;
constexpr std::size_t maxVisible = 24;
constexpr std::size_t terrainPrepareBatchSize = 16;
constexpr auto sourceRefreshInterval = std::chrono::seconds(10);
constexpr std::size_t maxUsgsDatumBytes = 64 * 1024;

int rasterRequestIntervals(ReliefTile tile) {
    // Preserve the native crop padding used by the raw cache at each scale.
    if (tile.zoom >= 17) return 128;
    if (tile.zoom >= 14) return 96;
    if (tile.zoom >= 10) return 64;
    if (tile.zoom >= 7) return 48;
    return 32;
}

double latitude(double y) {
    return std::atan(std::sinh(y / (metersPerDegree / radians))) / radians;
}

Bounds geographic(Bounds bounds) {
    return {bounds.west / metersPerDegree, latitude(bounds.south),
            bounds.east / metersPerDegree, latitude(bounds.north)};
}

struct TileRange {
    int minX, maxX, minY, maxY;
    [[nodiscard]] std::size_t count() const {
        return static_cast<std::size_t>(maxX - minX + 1) * (maxY - minY + 1);
    }
};

TileRange tileRange(Bounds bounds, int zoom) {
    const int count = 1 << zoom;
    const double span = worldWidth / count;
    const auto index = [&](double coordinate) {
        return static_cast<int>(std::floor((coordinate + worldWidth * 0.5) / span));
    };
    const int minX = index(bounds.west);
    return {minX, std::clamp(index(bounds.east), minX, minX + count - 1),
            std::clamp(index(-bounds.north), 0, count - 1),
            std::clamp(index(-bounds.south), 0, count - 1)};
}

int reliefZoom(double metersPerPixel, const auto& tileCount) {
    auto zoom = static_cast<int>(std::floor(std::clamp(
        std::log2(worldWidth / (metersPerPixel * 384)), 1.0, 18.0)));
    while (zoom > 1 && tileCount(zoom) > maxVisible) --zoom;
    return zoom;
}

std::size_t maximumTileCount(Bounds footprint, int zoom) {
    const int side = 1 << zoom;
    const double span = worldWidth / side;
    // A partly covered tile at either edge can increase the count as the view pans.
    // Leave room for rounding when a translated edge lands on a tile boundary.
    constexpr double roundoff = 8 * std::numeric_limits<double>::epsilon() * worldWidth;
    const auto axis = [&](double extent) {
        return static_cast<std::size_t>(std::min<double>(side, std::ceil((extent + roundoff) / span) + 1));
    };
    return axis(footprint.east - footprint.west) * axis(footprint.north - footprint.south);
}

std::vector<ReliefTile> tilesIn(Bounds bounds, int zoom) {
    const auto range = tileRange(bounds, zoom);
    const int count = 1 << zoom;
    std::vector<ReliefTile> result;
    result.reserve(range.count());
    for (int y = range.minY; y <= range.maxY; ++y) {
        for (int x = range.minX; x <= range.maxX; ++x) {
            result.push_back({zoom, (x % count + count) % count, y});
        }
    }
    return result;
}

Bounds prefetchExtent(Point center, double angle) {
    const double latitudeRadians = latitude(center.y) * radians;
    const double latitudeDelta = angle / radians;
    const double longitudeDelta = std::sin(angle) >= std::cos(latitudeRadians) ? 180.0 :
        std::asin(std::sin(angle) / std::cos(latitudeRadians)) / radians;
    return {center.x - longitudeDelta * metersPerDegree,
            mercator(0, latitudeRadians / radians - latitudeDelta).y,
            center.x + longitudeDelta * metersPerDegree,
            mercator(0, latitudeRadians / radians + latitudeDelta).y};
}

double distanceRank(Bounds bounds, Point center) {
    const double sine = std::sin(center.y * radians);
    const double cosine = std::cos(center.y * radians);
    const double delta = std::abs(std::remainder(bounds.center().x - center.x, 360.0));
    const double gap = std::max(0.0, delta - (bounds.east - bounds.west) * 0.5);
    const double factor = cosine * std::cos(gap * radians);
    const auto proximity = [&](double lat) { return sine * std::sin(lat) + factor * std::cos(lat); };
    const double south = bounds.south * radians;
    const double north = bounds.north * radians;
    const double closest = std::clamp(std::atan2(sine, factor), south, north);
    return 1 - std::min(1.0, std::max({proximity(closest), proximity(south), proximity(north)}));
}

double distanceRank(ReliefTile tile, Point center) {
    return distanceRank(geographic(reliefTileBounds(tile)), center);
}

void sortByDistance(std::vector<ReliefTile>& tiles, Point center) {
    std::vector<std::pair<double, ReliefTile>> ranked;
    ranked.reserve(tiles.size());
    for (const auto tile : tiles) ranked.emplace_back(distanceRank(tile, center), tile);
    std::ranges::sort(ranked);
    std::ranges::transform(ranked, tiles.begin(), &std::pair<double, ReliefTile>::second);
}

using Source = ReliefProvider;
constexpr auto sources = [] {
    std::array<Source, reliefProviderCount> result{};
    for (std::size_t index = 0; index < result.size(); ++index) result[index] = static_cast<Source>(index);
    return result;
}();

constexpr auto sourceIndex(Source source) { return static_cast<std::size_t>(source); }

bool globalSource(Source source) { return source == Source::etopo || source == Source::gebco; }

ReliefTile sourceTile(Source source, ReliefTile tile) {
    // Neighboring terrain tiles share a grid crop at source scale.
    int finestCrop = tile.zoom;
    switch (source) {
        case Source::gebco:
        case Source::ibcso: finestCrop = 10; break;
        case Source::ibcao: finestCrop = 11; break;
        case Source::ausBathyTopo: finestCrop = 12; break;
        case Source::pacificBathymetry: finestCrop = 15; break;
        case Source::etopo:
        case Source::noaaCrm:
        case Source::aw3d30:
        case Source::nasadem:
        case Source::srtm: finestCrop = 13; break;
        case Source::mapzen: finestCrop = 14; break;
        default: break;
    }
    if (tile.zoom > finestCrop) {
        const int shift = tile.zoom - finestCrop;
        return {finestCrop, tile.x >> shift, tile.y >> shift};
    }
    return tile;
}

std::string_view sourceName(Source source) { return reliefProviderInfo(source).key; }

constexpr std::array usgsRanges{
    Bounds{-125, 23, -65, 50}, Bounds{-180, 50, -129, 72}, Bounds{171, 50, 180, 54},
    Bounds{-161, 18, -154, 23}, Bounds{-68, 17, -64, 19},
    Bounds{144, 13, 147, 21}, Bounds{-171, -15, -168, -10}
};
constexpr int usgsDetailZoom = 9;

int minimumSourceZoom(Source source) {
    switch (source) {
    case Source::usgs: return usgsDetailZoom;
    case Source::pacificBathymetry: return 14;
    case Source::ibcao:
    case Source::aw3d30:
    case Source::copernicus30: return 11;
    case Source::linzCoastal: return 10;
    case Source::ibcso: return 7;
    case Source::copernicus90:
    case Source::ausBathyTopo:
    case Source::noaaCrm:
    case Source::gmrt:
    case Source::emodnet:
    case Source::chsNonna:
    case Source::nasadem:
    case Source::srtm:
    case Source::bluetopo: return 9;
    default: return 1;
    }
}

// Bounding filters limit requests sent to regional servers. The respective
// catalogues and raster masks decide whether the requested crop has coverage.
bool mayCover(Source source, Bounds area) {
    const auto intersects = [&](Bounds coverage) {
        const double shift = std::round((area.center().x - coverage.center().x) / 360.0) * 360.0;
        coverage.west += shift;
        coverage.east += shift;
        return area.intersects(coverage);
    };
    switch (source) {
        case Source::bluetopo: return intersects({-139, 16, -63, 61});
        case Source::emodnet: return intersects({-36, 15, 43, 90}) || intersects({-70.5, 11, -59.5, 19});
        case Source::ausBathyTopo: return intersects(ausBathyTopo2023Bounds);
        case Source::noaaCrm: return noaaCrmMayCover(area);
        case Source::pacificBathymetry: return pacificBathymetryMayCover(area);
        case Source::ibcso: return area.south < -50;
        case Source::ibcao: return ibcaoMayCover(area);
        case Source::chsNonna: return intersects({-145, 39, -42, 85.05113});
        case Source::linzCoastal: return intersects({166, -48, 179, -33});
        case Source::srtm: return area.north > -56 && area.south < 60;
        case Source::nasadem: return area.north > -56 && area.south < 61;
        case Source::aw3d30: return area.north > -84 && area.south < 84;
        case Source::usgs: return std::ranges::any_of(usgsRanges, intersects);
        default: return true;
    }
}

bool admitsDownload(Source source, ReliefTile tile) {
    return tile.zoom >= minimumSourceZoom(source) && mayCover(source, geographic(reliefTileBounds(tile)));
}

struct ReliefRequests {
    std::array<std::vector<ReliefTile>, sources.size()> tiles;
    ReliefProviderSelection capped{};
};

ReliefRequests reliefDownloadTiles(Bounds extent, Point center, ReliefProviderSelection enabled,
                                   std::optional<double> distanceLimit = {}) {
    // Match the nominal scale for an area fitted in the default window.
    constexpr Point overviewSize{1280, 800};
    const auto metersPerPixel = std::max((extent.east - extent.west) / overviewSize.x,
                                         (extent.north - extent.south) / overviewSize.y);
    const auto detail = reliefZoom(metersPerPixel, [&](int zoom) { return tileRange(extent, zoom).count(); });
    const auto inside = [&](ReliefTile tile) { return !distanceLimit || distanceRank(tile, center) <= *distanceLimit; };
    const auto intersection = [](Bounds a, Bounds b) {
        return Bounds{std::max(a.west, b.west), std::max(a.south, b.south),
                      std::min(a.east, b.east), std::min(a.north, b.north)};
    };
    const auto collectUsgs = [&](int zoom, std::set<ReliefTile>& accepted) {
        const int side = 1 << zoom;
        const double span = worldWidth / side;
        const double half = worldWidth / 2;
        const auto visit = [&](const auto& self, TileRange range, Bounds coverage) -> bool {
            const Bounds grid{range.minX * span - half, half - (range.maxY + 1) * span,
                              (range.maxX + 1) * span - half, half - range.minY * span};
            const auto overlap = intersection(grid, coverage);
            if (!overlap.valid() || (distanceLimit && distanceRank(geographic(overlap), center) > *distanceLimit)) {
                return true;
            }
            if (range.minX == range.maxX && range.minY == range.maxY) {
                accepted.insert({zoom, (range.minX % side + side) % side, range.minY});
                return accepted.size() <= maxVisible;
            }
            // Entire blocks outside the circle are rejected before visiting
            // individual tiles, even for a large radius grazing US coverage.
            auto second = range;
            if (range.maxX - range.minX >= range.maxY - range.minY) {
                range.maxX = range.minX + (range.maxX - range.minX) / 2;
                second.minX = range.maxX + 1;
            } else {
                range.maxY = (range.minY + range.maxY) / 2;
                second.minY = range.maxY + 1;
            }
            return self(self, range, coverage) && self(self, second, coverage);
        };
        for (const auto range : usgsRanges) {
            const auto lower = mercator(range.west, range.south);
            const auto upper = mercator(range.east, range.north);
            const double nearest = std::round((extent.center().x - (lower.x + upper.x) * 0.5) / worldWidth);
            for (const int copy : {-1, 0, 1}) {
                const double shift = (nearest + copy) * worldWidth;
                const auto coverage = intersection(extent, {lower.x + shift, lower.y, upper.x + shift, upper.y});
                if (coverage.valid() && !visit(visit, tileRange(coverage, zoom), coverage)) return false;
            }
        }
        return true;
    };

    ReliefRequests requests;
    const auto area = geographic(extent);
    for (const auto source : sources) {
        const auto index = sourceIndex(source);
        if (!enabled[index] || !mayCover(source, area)) continue;
        std::set<ReliefTile> selected;
        const auto collect = [&](int zoom) {
            std::set<ReliefTile> accepted;
            if (source == Source::usgs) {
                if (collectUsgs(zoom, accepted)) selected.merge(accepted);
                else requests.capped[index] = true;
                return;
            }
            // Restrict CLI requests to the selected viewport/near-radius
            // scale instead of silently requesting thousands of fine crops.
            if (tileRange(extent, zoom).count() > maxVisible) {
                requests.capped[index] = true;
                return;
            }
            for (const auto tile : tilesIn(extent, zoom)) {
                if (inside(tile) && admitsDownload(source, tile)) accepted.insert(sourceTile(source, tile));
            }
            selected.merge(accepted);
        };
        if (source == Source::usgs) {
            collect(detail);
            if (detail != usgsDetailZoom && !selected.empty()) collect(usgsDetailZoom);
        } else {
            collect(std::max(detail, minimumSourceZoom(source)));
        }
        requests.tiles[index].assign(selected.begin(), selected.end());
        sortByDistance(requests.tiles[index], center);
    }
    return requests;
}

fs::path rawPath(const fs::path& cache, Source source, ReliefTile tile, std::string_view suffix) {
    return cache / "relief-v1" / reliefProviderCacheKey(source) / std::to_string(tile.zoom) /
           std::to_string(tile.x) / (std::to_string(tile.y) + std::string(suffix));
}

enum class GridDatum { unknown, egm2008, hawaiiMsl, puertoRicoMsl };
constexpr std::array<std::string_view, 4> rawDatumNames{
    "unknown", "EGM2008", "NOAA_CRM_HAWAII_MSL", "NOAA_CRM_PUERTO_RICO_MSL"
};

std::optional<GridDatum> rawGridDatum(std::string_view value) {
    const auto datum = std::ranges::find(rawDatumNames, value);
    if (datum == rawDatumNames.end()) return {};
    return static_cast<GridDatum>(datum - rawDatumNames.begin());
}

struct GridMetadata {
    GridDatum datum{};
    ReliefRasterCoverage coverage{};
    bool empty{};
};

std::optional<GridMetadata> readableRawGrid(const fs::path& path, Source source, bool netcdf,
                                         std::uint64_t bytes, bool hasSidecars, std::stop_token stop) {
    std::ifstream input(path, std::ios::binary);
    std::array<char, 4> signature{};
    if (!input.read(signature.data(), signature.size())) return {};
    if (netcdf) {
        if (signature[0] != 'C' || signature[1] != 'D' || signature[2] != 'F' ||
            (signature[3] != 1 && signature[3] != 2 && signature[3] != 5) ||
            !relief_detail::NetcdfExtent(input, bytes, signature[3]).complete()) return {};
    } else if (signature != std::array<char, 4>{'I', 'I', 42, 0} &&
               signature != std::array<char, 4>{'M', 'M', 0, 42}) {
        return {};
    }

    registerGdalDrivers();
    const CPLErrorHandlerPusher quiet(CPLQuietErrorHandler);
    const std::array drivers{netcdf ? "netCDF" : "GTiff", static_cast<const char*>(nullptr)};
    const std::unique_ptr<GDALDataset, decltype(&GDALClose)> raster(
        static_cast<GDALDataset*>(GDALOpenEx(chart::platform::narrow(path).c_str(), GDAL_OF_RASTER | GDAL_OF_READONLY,
                                             drivers.data(), nullptr, nullptr)), &GDALClose);
    if (!raster) return {};
    const auto width = raster->GetRasterXSize();
    const auto height = raster->GetRasterYSize();
    constexpr int maxGridDimension = 2048;
    if (width < 1 || width > maxGridDimension || height < 1 || height > maxGridDimension) return {};
    const auto bandCount = raster->GetRasterCount();
    const auto hasAlpha = !netcdf && bandCount == 2 &&
        raster->GetRasterBand(2)->GetColorInterpretation() == GCI_AlphaBand;
    const auto* reference = raster->GetSpatialRef();
    std::array<double, 6> transform{}, inverse{};
    if ((bandCount != 1 && !hasAlpha) || (!netcdf && !reference) ||
        (reference && !reference->IsGeographic() && !reference->IsProjected()) ||
        raster->GetGeoTransform(transform.data()) != CE_None ||
        !std::ranges::all_of(transform, [](double value) { return std::isfinite(value); }) ||
        !GDALInvGeoTransform(transform.data(), inverse.data())) return {};

    std::array<double, 4096> samples{};
    const int rowsPerRead = static_cast<int>(samples.size()) / width;
    bool hasElevation = false;
    auto* firstBand = raster->GetRasterBand(1);
    // Only mark an elevation band dense after validating every sample.
    bool dense = !netcdf && !hasSidecars && bandCount == 1 && reference && !reference->IsCompound() &&
        raster->GetGCPCount() == 0 && !raster->GetMetadata("RPC") && !raster->GetMetadata("GEOLOCATION") &&
        firstBand->GetRasterDataType() == GDT_Float32 && firstBand->GetOverviewCount() == 0 &&
        (firstBand->GetMaskFlags() == GMF_ALL_VALID || firstBand->GetMaskFlags() == GMF_NODATA) &&
        firstBand->GetScale() == 1 && firstBand->GetOffset() == 0;
    bool positive = true, nonPositive = true;
    for (int i = 1; i <= bandCount; ++i) {
        auto* band = raster->GetRasterBand(i);
        const auto type = band->GetRasterDataType();
        if (type == GDT_Unknown || GDALDataTypeIsComplex(type)) return {};
        int hasNoData = 0;
        const auto noData = band->GetNoDataValue(&hasNoData);
        const bool finiteFloatNoData = hasNoData && std::abs(noData) <= std::numeric_limits<float>::max();
        for (int y = 0; y < height; y += rowsPerRead) {
            if (stop.stop_requested()) return {};
            const int rows = std::min(rowsPerRead, height - y);
            if (band->RasterIO(GF_Read, 0, y, width, rows, samples.data(), width, rows,
                               GDT_Float64, 0, 0, nullptr) != CE_None) return {};
            if (dense) {
                for (double value : std::span(samples).first(width * rows)) {
                    // The Float32 GDAL warp masks values within its NoData tolerance.
                    if (!(std::abs(value) <= 12'000) ||
                        (finiteFloatNoData && ARE_REAL_EQUAL(static_cast<float>(value), static_cast<float>(noData)))) {
                        dense = false;
                        break;
                    }
                    positive &= value >= std::numeric_limits<float>::min();
                    nonPositive &= value <= 0;
                }
                hasElevation |= dense;
            }
            if (i == 1 && !hasElevation) {
                hasElevation = std::ranges::any_of(std::span(samples).first(width * rows), [&](double sample) {
                    return std::isfinite(sample) && (!hasNoData || sample != noData);
                });
            }
        }
    }
    if (!hasElevation && source != Source::gmrt) return {};
    // ERDDAP ETOPO 2022 raster metadata describes its EGM2008 heights.
    // Read this from the validated GDAL handle instead of reopening the file.
    bool etopo = false, egm2008 = false;
    if (source == Source::etopo) {
        for (auto item = raster->GetMetadata(); item && *item; ++item) {
            const std::string_view entry(*item);
            etopo |= entry.find("ETOPO 2022") != std::string_view::npos;
            egm2008 |= entry.find("EGM2008 height") != std::string_view::npos;
        }
    }
    auto coverage = ReliefRasterCoverage::unchecked;
    if (dense) dense = CPLStringList(raster->GetFileList()).Count() == 1;
    if (dense) coverage = positive ? ReliefRasterCoverage::positive :
        nonPositive ? ReliefRasterCoverage::nonPositive : ReliefRasterCoverage::dense;
    auto datum = etopo && egm2008 ? GridDatum::egm2008 : GridDatum::unknown;
    if (source == Source::noaaCrm) {
        const auto* reference = raster->GetMetadataItem("VERTICAL_DATUM");
        const auto declared = reference ? rawGridDatum(reference) : std::nullopt;
        if (!declared || *declared == GridDatum::unknown) return {};
        datum = *declared;
    }
    return GridMetadata{datum, coverage, !hasElevation};
}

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
                                  std::stop_token stop) {
        chart::platform::FileInfo info {};
        if (stop.stop_requested() || chart::platform::lstat(path, &info) != 0 ||
            !S_ISREG(info.st_mode) || info.st_size < 4) return {};
        const auto sidecars = relief_detail::rasterSidecarIdentity(path, netcdf);
        const auto found = std::ranges::find(entries_, path, &Entry::path);
        if (found != entries_.end() && sameFile(found->info, info) && found->sidecars == sidecars) {
            return inspectResult(info, sidecars, found->metadata);
        }
        // Memos name the raster by content, so they remain valid in a copy
        // of the cache on another installation.
        const auto identity = useMemos_ && !memo.empty() ? relief_detail::rasterIdentity(path, netcdf, stop) : std::string{};
        const auto stored = identity.empty() ? std::nullopt : memoMetadata(memo, identity);
        const auto metadata = stored ? stored : readableRawGrid(path, source, netcdf, info.st_size, !sidecars.empty(), stop);
        chart::platform::FileInfo after {};
        if (stop.stop_requested() || chart::platform::lstat(path, &after) != 0 || !sameFile(info, after) ||
            sidecars != relief_detail::rasterSidecarIdentity(path, netcdf)) return {};
        remember(path, info, sidecars, metadata);
        const auto result = inspectResult(info, sidecars, metadata);
        if (result) {
            if (stored) markCacheEntryUsed(memo);
            else storeMemo(memo, identity, *result);
        }
        return result;
    }

    std::optional<RawGrid> renamed(const fs::path& path, const RawGrid& grid, bool netcdf, const fs::path& memo) {
        chart::platform::FileInfo info {};
        // A rename can change ctime; check the published inode, size and mtime
        // before carrying the verification result to its new cache path.
        if (chart::platform::lstat(path, &info) != 0 || !S_ISREG(info.st_mode) || !sameData(info, grid.info)) return {};
        if (grid.sidecars != relief_detail::rasterSidecarIdentity(path, netcdf)) return {};
        const RawGrid published{info, grid.sidecars, grid.metadata};
        remember(path, info, grid.sidecars, grid.metadata);
        if (useMemos_ && !memo.empty()) {
            // Keep the memo only for the raster that was verified, unchanged
            // while it was hashed.
            const auto identity = relief_detail::rasterIdentity(path, netcdf);
            chart::platform::FileInfo after {};
            if (!identity.empty() && chart::platform::lstat(path, &after) == 0 && sameFile(info, after) &&
                grid.sidecars == relief_detail::rasterSidecarIdentity(path, netcdf)) {
                storeMemo(memo, identity, published);
            }
        }
        return published;
    }

    std::optional<GebcoTypeIdentifiers> gebcoTypes(const fs::path& elevation, std::string_view heightIdentity,
                                                  std::stop_token stop) {
        if (elevation.extension() != ".nc" || stop.stop_requested()) return {};
        auto path = gebcoTypeIdentifierPath(elevation);
        auto identity = gebcoTypeIdentifierIdentity(path);
        if (identity.empty()) return {};
        const auto previous = std::ranges::find(types_, path, &TypeEntry::path);
        if (previous != types_.end() && previous->heightIdentity == heightIdentity &&
            previous->typeIdentity == identity) {
            if (!previous->valid) return {};
            return GebcoTypeIdentifiers{std::move(path), std::move(identity)};
        }
        const bool valid = validGebcoTypeIdentifiers(elevation, path, stop);
        if (stop.stop_requested() || gebcoTypeIdentifierIdentity(path) != identity) return {};
        if (previous != types_.end()) types_.erase(previous);
        if (types_.size() == 64) types_.pop_front();
        types_.push_back({path, std::string(heightIdentity), identity, valid});
        if (!valid) return {};
        return GebcoTypeIdentifiers{std::move(path), std::move(identity)};
    }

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
                  std::optional<GridMetadata> metadata) {
        const auto found = std::ranges::find(entries_, path, &Entry::path);
        if (found != entries_.end()) entries_.erase(found);
        if (entries_.size() == 64) entries_.pop_front();
        entries_.push_back({path, info, sidecars, metadata});
    }

    static std::optional<RawGrid> inspectResult(const chart::platform::FileInfo& info, const std::string& sidecars,
                                                std::optional<GridMetadata> metadata) {
        if (!metadata) return {};
        return RawGrid{info, sidecars, *metadata};
    }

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

    static std::optional<GridMetadata> memoMetadata(const fs::path& memo, std::string_view identity) {
        try {
            const auto bytes = readWholeFile(memo, 256);
            const std::string_view text(reinterpret_cast<const char*>(bytes.data()), bytes.size());
            const auto stamp = memoStamp(identity);
            if (text.starts_with(stamp)) {
                const auto body = text.substr(stamp.size());
                GridMetadata result;
                const auto separator = body.find('+');
                const auto datum = rawGridDatum(body.substr(0, separator));
                if (!datum) return {};
                result.datum = *datum;
                if (separator == body.npos) return result;
                const auto qualifier = body.substr(separator);
                if (qualifier == "+empty") result.empty = true;
                else if (qualifier == "+dense") result.coverage = ReliefRasterCoverage::dense;
                else if (qualifier == "+positive") result.coverage = ReliefRasterCoverage::positive;
                else if (qualifier == "+nonpositive") result.coverage = ReliefRasterCoverage::nonPositive;
                else return {};
                return result;
            }
        } catch (const std::runtime_error&) {
            // A memo is an optional shortcut. The raster itself is authoritative.
        }
        return {};
    }

    void storeMemo(const fs::path& memo, std::string_view identity, const RawGrid& grid) const {
        if (!useMemos_ || memo.empty() || identity.empty()) return;
        auto body = memoStamp(identity);
        body += rawDatumNames[static_cast<std::size_t>(grid.metadata.datum)];
        if (grid.metadata.empty) body += "+empty";
        switch (grid.metadata.coverage) {
        case ReliefRasterCoverage::unchecked: break;
        case ReliefRasterCoverage::dense: body += "+dense"; break;
        case ReliefRasterCoverage::positive: body += "+positive"; break;
        case ReliefRasterCoverage::nonPositive: body += "+nonpositive"; break;
        }
        try {
            publishFile(memo, {std::span(reinterpret_cast<const std::uint8_t*>(body.data()), body.size())});
        } catch (const std::runtime_error&) {
            // Offline reads still work when a disposable memo cannot be written.
        }
    }

    bool useMemos_;
    std::deque<Entry> entries_;
    std::deque<TypeEntry> types_;
};

fs::path rawGridMemo(const fs::path& cache, Source source, ReliefTile tile, bool netcdf) {
    return rawPath(cache, source, tile, netcdf ? ".nc.memo" : ".tif.memo");
}

struct RawRaster {
    fs::path path;
    RawGrid grid;
    bool substitutedGlo30{};
    [[nodiscard]] explicit operator bool() const noexcept { return !path.empty(); }
    [[nodiscard]] bool hasElevation() const noexcept { return !path.empty() && !grid.metadata.empty; }
};

RawRaster noCoverage(const fs::path& cache, Source source, ReliefTile tile) {
    for (const auto suffix : {".no-coverage", ".no-survey"}) {
        auto marker = rawPath(cache, source, tile, suffix);
        chart::platform::FileInfo info{};
        std::error_code error;
        const auto modified = fs::last_write_time(marker, error);
        if (!error && fs::file_time_type::clock::now() - modified <= std::chrono::days(7) &&
            chart::platform::lstat(marker, &info) == 0 && S_ISREG(info.st_mode) && info.st_size == 1) {
            return {std::move(marker), {info, {}, {.empty = true}}};
        }
    }
    return {};
}

RawRaster rememberNoCoverage(const fs::path& cache, Source source, ReliefTile tile, std::stop_token stop) {
    if (stop.stop_requested()) return {};
    const auto marker = rawPath(cache, source, tile, ".no-coverage");
    constexpr std::array<std::uint8_t, 1> missingCoverage{1};
    publishFile(marker, {missingCoverage});
    return noCoverage(cache, source, tile);
}

RawRaster cachedRaw(const fs::path& cache, Source source, ReliefTile tile, RawGridChecks& checks, std::stop_token stop) {
    const auto probe = [&](bool netcdf) -> RawRaster {
        auto path = rawPath(cache, source, tile, netcdf ? ".nc" : ".tif");
        const auto checked = checks.inspect(path, source, netcdf, rawGridMemo(cache, source, tile, netcdf), stop);
        return checked ? RawRaster{std::move(path), *checked} : RawRaster{};
    };
    auto tiff = probe(false);
    if (tiff.hasElevation()) return tiff;
    if (globalSource(source)) {
        if (auto netcdf = probe(true); netcdf) return netcdf;
    }
    return tiff ? std::move(tiff) : noCoverage(cache, source, tile);
}

std::optional<int> cacheTileIndex(const fs::path& component) {
    const auto& text = component.generic_string();
    int value{};
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
    if (error != std::errc{} || end != text.data() + text.size() || value < 0 ||
        std::to_string(value) != text) return {};
    return value;
}

std::vector<RawRaster> cachedFinerRasters(const fs::path& cache, Source source, ReliefTile parent,
                                         RawGridChecks& checks, std::stop_token stop) {
    constexpr int maxZoom = 18;
    constexpr std::size_t maxRasters = 16;
    const auto cellsAtMaxZoom = [](int zoom) { return std::int64_t{1} << (2 * (maxZoom - zoom)); };
    auto uncoveredCells = cellsAtMaxZoom(parent.zoom);
    std::vector<RawRaster> rasters;
    std::vector<ReliefTile> covered;
    const auto add = [&](ReliefTile tile) {
        if (auto raster = cachedRaw(cache, source, tile, checks, stop); raster.hasElevation()) {
            rasters.push_back(std::move(raster));
            covered.push_back(tile);
            uncoveredCells -= cellsAtMaxZoom(tile.zoom);
        }
    };

    for (const int y : {0, 1}) {
        for (const int x : {0, 1}) {
            add({parent.zoom + 1, parent.x * 2 + x, parent.y * 2 + y});
        }
    }

    // Fill unused branches from the sparse cache. A usable child keeps
    // precedence within its own footprint without masking its siblings.
    const auto sourceDirectory = cache / "relief-v1" / reliefProviderCacheKey(source);
    for (int zoom = parent.zoom + 2; zoom <= maxZoom && uncoveredCells != 0 && rasters.size() < maxRasters &&
         !stop.stop_requested(); ++zoom) {
        const int scale = 1 << (zoom - parent.zoom);
        const int west = parent.x * scale;
        const int north = parent.y * scale;
        const auto level = sourceDirectory / std::to_string(zoom);
        std::error_code levelError;
        if (!fs::is_directory(fs::symlink_status(level, levelError))) continue;
        const auto isCovered = [&](int x, int y) {
            return std::ranges::any_of(covered, [&](ReliefTile tile) {
                const int shift = zoom - tile.zoom;
                return (x >> shift) == tile.x && (y >> shift) == tile.y;
            });
        };
        std::vector<ReliefTile> candidates;
        if (scale <= 64) {
            // The cache paths are already keyed by the tile coordinates.
            // Probe small footprints directly even when this level has many
            // unrelated columns or rows.
            const auto isGrid = [](const fs::path& path) {
                std::error_code error;
                return fs::is_regular_file(fs::symlink_status(path, error));
            };
            for (int x = west; x < west + scale && !stop.stop_requested(); ++x) {
                const auto column = level / std::to_string(x);
                std::error_code error;
                if (!fs::is_directory(fs::symlink_status(column, error))) continue;
                for (int y = north; y < north + scale && !stop.stop_requested(); ++y) {
                    if (isCovered(x, y)) continue;
                    const auto row = std::to_string(y);
                    if (isGrid(column / (row + ".tif")) || (globalSource(source) && isGrid(column / (row + ".nc")))) {
                        candidates.push_back({zoom, x, y});
                    }
                }
            }
        } else {
            // Sparse deep levels can span too many coordinates for direct
            // probes. Limit enumeration separately at each level so a busy
            // directory never prevents searching a later level.
            std::size_t entriesLeft = 512;
            const auto scanColumn = [&](const fs::path& column, int x) {
                std::error_code rowError;
                for (fs::directory_iterator row(column, rowError), rowEnd;
                     !rowError && row != rowEnd && entriesLeft != 0 && !stop.stop_requested(); row.increment(rowError)) {
                    --entriesLeft;
                    const auto extension = row->path().extension();
                    if (extension != ".tif" && (!globalSource(source) || extension != ".nc")) continue;
                    const auto y = cacheTileIndex(row->path().stem());
                    if (y && *y >= north && *y < north + scale && !isCovered(x, *y)) {
                        candidates.push_back({zoom, x, *y});
                    }
                }
            };
            if (scale <= 512) {
                for (int x = west; x < west + scale && entriesLeft != 0 && !stop.stop_requested(); ++x) {
                    scanColumn(level / std::to_string(x), x);
                }
            } else {
                std::error_code columnError;
                for (fs::directory_iterator column(level, columnError), end;
                     !columnError && column != end && entriesLeft != 0 && !stop.stop_requested(); column.increment(columnError)) {
                    --entriesLeft;
                    const auto x = cacheTileIndex(column->path().filename());
                    if (x && *x >= west && *x < west + scale) scanColumn(column->path(), *x);
                }
            }
        }
        const auto rank = [&](ReliefTile tile) {
            const auto x = static_cast<std::int64_t>(tile.x - west) * 2 + 1 - scale;
            const auto y = static_cast<std::int64_t>(tile.y - north) * 2 + 1 - scale;
            return std::tuple{x * x + y * y, tile.y, tile.x};
        };
        std::ranges::sort(candidates, {}, rank);
        candidates.erase(std::unique(candidates.begin(), candidates.end()), candidates.end());
        for (const auto tile : candidates) {
            if (stop.stop_requested() || rasters.size() == maxRasters) break;
            add(tile);
        }
    }
    return rasters;
}

std::string reliefTileLabel(ReliefTile tile) {
    return std::to_string(tile.zoom) + '/' + std::to_string(tile.x) + '/' + std::to_string(tile.y);
}

std::set<ReliefTile> cachedReliefTiles(const fs::path& cache, ReliefProviderSelection providers, std::stop_token stop) {
    std::set<ReliefTile> result;
    RawGridChecks checks(true);
    for (const auto source : sources) {
        if (!providers[sourceIndex(source)]) continue;
        const auto directory = cache / "relief-v1" / reliefProviderCacheKey(source);
        std::error_code error;
        const auto status = fs::symlink_status(directory, error);
        if (error == std::errc::no_such_file_or_directory) continue;
        const auto check = [&](const fs::path& path) {
            if (error) throw std::system_error(error, "Cannot scan cached relief rasters in " + path.string());
        };
        check(directory);
        if (!fs::is_directory(status)) continue;
        for (fs::recursive_directory_iterator it(directory, error), end;
             !error && it != end && !stop.stop_requested(); it.increment(error)) {
            const auto extension = it->path().extension();
            if (extension != ".tif" && (!globalSource(source) || extension != ".nc")) continue;
            std::error_code statusError;
            const auto fileStatus = it->symlink_status(statusError);
            if (statusError && statusError != std::errc::no_such_file_or_directory) {
                throw std::system_error(statusError, "Cannot scan cached relief rasters in " + it->path().string());
            }
            if (!fs::is_regular_file(fileStatus)) continue;
            const auto relative = it->path().lexically_relative(directory);
            if (std::distance(relative.begin(), relative.end()) != 3) continue;
            const auto zoom = cacheTileIndex(*relative.begin());
            const auto x = cacheTileIndex(relative.parent_path().filename());
            const auto y = cacheTileIndex(relative.stem());
            if (!zoom || *zoom < 1 || *zoom > 18 || !x || !y) continue;
            const auto side = 1 << *zoom;
            if (*x >= side || *y >= side) continue;
            const ReliefTile tile{*zoom, *x, *y};
            if (source == Source::gmrt) {
                const auto raw = cachedRaw(cache, source, tile, checks, stop);
                if (raw && raw.grid.metadata.empty) continue;
            }
            result.insert(tile);
        }
        check(directory);
    }
    return result;
}

std::string etopoQuery(Bounds bounds) {
    // ETOPO's axes start half a 15 arc-second sample inside -90° and 0°.
    // Select absolute integer indices and a globally aligned stride so
    // sampling agrees across overlapping crops.
    constexpr int samplesPerDegree = 240;
    const int stride = std::max(1, static_cast<int>(std::ceil(
        std::max(bounds.east - bounds.west, bounds.north - bounds.south) * samplesPerDegree / 192)));
    const auto indices = [&](double lo, double hi, int offset, int range) {
        const int last = range * samplesPerDegree - 1;
        const double firstPixel = (lo + offset) * samplesPerDegree - 0.5;
        const double lastPixel = (hi + offset) * samplesPerDegree - 0.5;
        const int first = std::max(0, (static_cast<int>(std::floor(firstPixel / stride)) - 1) * stride);
        const int end = std::min(last, (static_cast<int>(std::ceil(lastPixel / stride)) + 1) * stride);
        return "%5B" + std::to_string(first) + ":" + std::to_string(stride) + ":" +
               std::to_string(end) + "%5D";
    };
    // XYZ tiles at zoom one and above have an edge at the Greenwich seam.
    // Keep the padded crop on the tile's longitude axis near that edge.
    const bool west = bounds.center().x < 0;
    const double lonWest = west ? bounds.west + 360 : std::max(0.0, bounds.west);
    const double lonEast = west ? std::min(0.0, bounds.east) + 360 : bounds.east;
    return "https://oceanwatch.pifsc.noaa.gov/erddap/griddap/ETOPO_2022_v1_15s.nc?z" +
           indices(bounds.south, bounds.north, 90, 180) + indices(lonWest, lonEast, 0, 360);
}

std::string usgsQuery(Bounds bounds) {
    return "https://elevation.nationalmap.gov/arcgis/rest/services/3DEPElevation/ImageServer/exportImage?bbox=" +
        std::to_string(bounds.west) + "%2C" + std::to_string(bounds.south) + "%2C" +
        std::to_string(bounds.east) + "%2C" + std::to_string(bounds.north) +
        "&bboxSR=3857&imageSR=3857&size=300%2C300&format=tiff&pixelType=F32&noData=-9999"
        "&interpolation=RSP_BilinearInterpolation&adjustAspectRatio=false&f=image";
}

std::string usgsDatumQuery(Bounds bounds) {
    // The datums of every 3DEP DEM in the mosaic the raster request draws from.
    return "https://elevation.nationalmap.gov/arcgis/rest/services/3DEPElevation/ImageServer/query?where=Category%3D1"
        "&geometry=" + std::to_string(bounds.west) + "%2C" + std::to_string(bounds.south) + "%2C" +
        std::to_string(bounds.east) + "%2C" + std::to_string(bounds.north) +
        "&geometryType=esriGeometryEnvelope&inSR=3857&spatialRel=esriSpatialRelIntersects&outFields=VerticalDatum"
        "&returnDistinctValues=true&returnGeometry=false&f=json";
}

fs::path datumSidecar(const fs::path& raster) {
    auto path = raster;
    path += ".vdatum";
    return path;
}

std::string fileText(const fs::path& path) {
    std::ifstream input(path, std::ios::binary);
    if (!input) return {};
    std::array<char, maxUsgsDatumBytes + 1> text;
    input.read(text.data(), text.size());
    if (!input.eof() || input.bad()) return {};
    return {text.data(), static_cast<std::size_t>(input.gcount())};
}

// 3DEP reports each DEM's vertical datum in its catalogue. A raster is taken
// to be in NAVD 88 only when every DEM its request could draw from says so.
std::optional<VerticalDatum> cachedUsgsDatum(const fs::path& raster) {
    const auto sidecar = datumSidecar(raster);
    std::error_code error;
    if (!fs::is_regular_file(sidecar, error)) return {};
    return usgsCatalogueDatum(fileText(sidecar));
}

class StagingDirectory {
public:
    explicit StagingDirectory(const fs::path& parent) {
        fs::create_directories(parent);
        auto pattern = (parent / ".dem-download-XXXXXX").string();
        if (!chart::platform::mkdtemp(pattern.data())) {
            throw std::system_error(errno, std::generic_category(), "Create relief download staging directory");
        }
        path = pattern;
    }
    ~StagingDirectory() {
        std::error_code error;
        fs::remove_all(path, error);
    }
    fs::path path;
};

Bounds requestBounds(ReliefTile tile, int halo = 3) {
    auto bounds = reliefTileBounds(tile);
    const double pad = (bounds.east - bounds.west) / rasterRequestIntervals(tile) * halo;
    return {bounds.west - pad, bounds.south - pad, bounds.east + pad, bounds.north + pad};
}

// Records which datums the 3DEP mosaic for this request uses. The raster
// itself carries no vertical datum.
std::optional<VerticalDatum> fetchUsgsDatums(const fs::path& raster, ReliefTile tile,
                                           const ReliefDownload& download, std::stop_token stop) {
    if (auto datum = cachedUsgsDatum(raster)) return datum;
    const auto sidecar = datumSidecar(raster);
    const StagingDirectory staging(raster.parent_path());
    const auto pending = staging.path / sidecar.filename();
    download(usgsDatumQuery(requestBounds(tile)), pending, stop);
    if (stop.stop_requested()) return {};
    // Keep only an answer. A service error or an empty catalogue stays
    // unrecorded: the raster is left out for now, and the next load asks again.
    auto datum = usgsCatalogueDatum(fileText(pending));
    if (datum) fs::rename(pending, sidecar);
    return datum;
}

Bounds geographicRequest(Bounds bounds) {
    return geographic({std::max(-worldWidth * 0.5, bounds.west),
                       std::max(-worldWidth * 0.5, bounds.south),
                       std::min(worldWidth * 0.5, bounds.east),
                       std::min(worldWidth * 0.5, bounds.north)});
}

std::string gebcoQuery(Bounds bounds, bool typeIdentifiers = false) {
    constexpr double samplesPerDegree = 240;
    const auto stride = std::max(1u, static_cast<unsigned>(std::ceil(
        std::max(bounds.east - bounds.west, bounds.north - bounds.south) * samplesPerDegree / 192)));
    // The service strides from the subset's first sample; choose a shared
    // global lattice so neighboring coarse queries contain matching values.
    const auto align = [stride](double degree, int origin, bool upper) {
        const double index = (degree - origin) * samplesPerDegree - 0.5;
        const double steps = upper ? std::ceil(index / stride) : std::floor(index / stride);
        return origin + (steps * stride + 0.5) / samplesPerDegree;
    };
    const Bounds aligned{std::max(-180.0, align(bounds.west, -180, false)),
                         std::max(-90.0, align(bounds.south, -90, false)),
                         std::min(180.0, align(bounds.east, -180, true)),
                         std::min(90.0, align(bounds.north, -90, true))};
    return typeIdentifiers ? gebcoTypeIdentifierSubsetUrl(aligned, stride) : gebcoSubsetUrl(aligned, stride);
}

const ReliefDownload& reliefTransport(const ReliefDownload& configured) {
    static const ReliefDownload network = downloadReliefRaster;
    return configured ? configured : network;
}

std::optional<GebcoTypeIdentifiers> fetchGebcoTypes(const fs::path& elevation, std::string_view heightIdentity,
    ReliefTile tile, const ReliefDownload& download, RawGridChecks& checks, std::stop_token stop) {
    if (stop.stop_requested()) return {};
    if (auto cached = checks.gebcoTypes(elevation, heightIdentity, stop)) return cached;
    const auto output = gebcoTypeIdentifierPath(elevation);
    const StagingDirectory staging(output.parent_path());
    const auto pending = staging.path / output.filename();
    reliefTransport(download)(gebcoQuery(geographicRequest(requestBounds(tile)), true), pending, stop);
    if (stop.stop_requested() || !validGebcoTypeIdentifiers(elevation, pending, stop)) return {};
    if (stop.stop_requested()) return {};
    fs::rename(pending, output);
    return checks.gebcoTypes(elevation, heightIdentity, stop);
}

std::string gmrtQuery(Bounds bounds, ReliefTile tile) {
    const auto scene = reliefTileBounds(tile);
    const double metres = (scene.east - scene.west) * std::cos(bounds.center().y * radians);
    const auto resolution = std::max(120u, static_cast<unsigned>(std::ceil(metres / 192)));
    return "https://www.gmrt.org/services/GridServer?layer=topo-mask&format=geotiff&mresolution=" +
        std::to_string(resolution) + "&west=" + std::to_string(bounds.west) + "&south=" +
        std::to_string(bounds.south) + "&east=" + std::to_string(bounds.east) + "&north=" + std::to_string(bounds.north);
}

std::size_t transferMemory(Source source) {
    switch (source) {
    case Source::srtm:
    case Source::nasadem: return 32U << 20;
    case Source::mapzen:
    case Source::ausBathyTopo:
    case Source::noaaCrm:
    case Source::pacificBathymetry:
    case Source::ibcao:
    case Source::ibcso:
    case Source::aw3d30:
    case Source::bluetopo:
    case Source::emodnet:
    case Source::chsNonna:
    case Source::linzCoastal:
    case Source::copernicus30:
    case Source::copernicus90: return 8U << 20;
    default: return 256U << 10;
    }
}

RawRaster completeCachedGlo30(const fs::path& cache, Source source, ReliefTile tile, RawGridChecks& checks,
                            const ReliefProviderSelection& enabled, std::stop_token stop) {
    if (source != Source::copernicus90 || tile.zoom < minimumSourceZoom(Source::copernicus30) ||
        !enabled[sourceIndex(Source::copernicus30)]) return {};
    auto finer = cachedRaw(cache, Source::copernicus30, tile, checks, stop);
    // Published crops use identical request bounds. A dense certificate
    // guarantees this crop has no gaps for the coarser DEM to fill.
    if (!finer || finer.grid.metadata.empty || finer.grid.metadata.coverage == ReliefRasterCoverage::unchecked) return {};
    finer.substitutedGlo30 = true;
    return finer;
}

RawRaster fetchRaw(const fs::path& cache, Source source, ReliefTile tile, const ReliefDownload& download,
                   RawGridChecks& checks, CopernicusRelief* copernicus, ReliefProviderSelection enabled,
                   std::stop_token stop) {
    const GdalCancellationScope cancellation(stop);
    if (auto existing = cachedRaw(cache, source, tile, checks, stop)) return existing;
    if (auto finer = completeCachedGlo30(cache, source, tile, checks, enabled, stop); finer) return finer;
    const bool netcdf = globalSource(source);
    const auto output = rawPath(cache, source, tile, netcdf ? ".nc" : ".tif");
    const auto bounds = requestBounds(tile);
    const auto geographicBounds = geographicRequest(bounds);
    const StagingDirectory staging(output.parent_path());
    const auto pending = staging.path / output.filename();
    if (stop.stop_requested()) return {};
    const auto& transport = reliefTransport(download);
    const auto customTile = download ? AuxiliaryReliefFetch([&](std::string_view url, const fs::path& path,
                                                               std::stop_token token) {
        download(url, path, token);
        if (token.stop_requested()) return false;
        std::error_code error;
        const auto bytes = fs::file_size(path, error);
        return !error && bytes != 0;
    }) : AuxiliaryReliefFetch{};
    switch (source) {
    case Source::mapzen:
        if (!downloadMapzenRelief(geographicBounds, tile.zoom, pending, stop, customTile)) {
            return rememberNoCoverage(cache, source, tile, stop);
        }
        break;
    case Source::srtm:
        if (!downloadSrtmRelief(geographicBounds, tile.zoom, pending, stop, customTile)) {
            return rememberNoCoverage(cache, source, tile, stop);
        }
        break;
    case Source::nasadem:
        if (!downloadNasademRelief(geographicBounds, pending, stop, customTile)) {
            return rememberNoCoverage(cache, source, tile, stop);
        }
        break;
    case Source::aw3d30:
        if (!downloadAw3d30Relief(geographicBounds, pending, stop, customTile)) {
            return rememberNoCoverage(cache, source, tile, stop);
        }
        break;
    case Source::etopo: transport(etopoQuery(geographicBounds), pending, stop); break;
    case Source::gebco: transport(gebcoQuery(geographicBounds), pending, stop); break;
    case Source::gmrt: transport(gmrtQuery(geographicBounds, tile), pending, stop); break;
    case Source::usgs: transport(usgsQuery(bounds), pending, stop); break;
    case Source::bluetopo:
        if (!downloadBlueTopoRelief(cache, geographicBounds, pending, stop)) {
            return rememberNoCoverage(cache, source, tile, stop);
        }
        break;
    case Source::emodnet:
        if (!downloadEmodnetRelief(geographicBounds, pending, stop)) {
            return rememberNoCoverage(cache, source, tile, stop);
        }
        break;
    case Source::chsNonna:
        if (!downloadChsNonnaRelief(geographicBounds, pending, stop)) {
            return rememberNoCoverage(cache, source, tile, stop);
        }
        break;
    case Source::ausBathyTopo:
        if (!downloadAusBathyTopoRelief(geographicBounds, pending, stop)) {
            return rememberNoCoverage(cache, source, tile, stop);
        }
        break;
    case Source::noaaCrm:
        if (!downloadNoaaCrmRelief(geographicBounds, pending, stop)) {
            return rememberNoCoverage(cache, source, tile, stop);
        }
        break;
    case Source::pacificBathymetry:
        if (!downloadPacificBathymetry(geographicBounds, pending, stop)) {
            return rememberNoCoverage(cache, source, tile, stop);
        }
        break;
    case Source::ibcso:
        if (!downloadIbcsoRelief(geographicBounds, pending, stop)) {
            return rememberNoCoverage(cache, source, tile, stop);
        }
        break;
    case Source::ibcao:
        if (!downloadIbcaoRelief(geographicBounds, pending, stop)) {
            return rememberNoCoverage(cache, source, tile, stop);
        }
        break;
    case Source::linzCoastal:
        if (!downloadLinzCoastalRelief(cache, geographicBounds, pending, stop)) {
            return rememberNoCoverage(cache, source, tile, stop);
        }
        break;
    case Source::copernicus30:
    case Source::copernicus90:
        if (!copernicus->writeCrop(source, geographicBounds, cache, pending, transport, stop)) {
            return rememberNoCoverage(cache, source, tile, stop);
        }
        break;
    default: throw std::invalid_argument("Unknown relief source");
    }
    if (stop.stop_requested()) return {};
    const auto verified = checks.inspect(pending, source, netcdf, {}, stop);
    if (!verified) {
        if (stop.stop_requested()) return {};
        throw std::runtime_error("Relief server returned an incomplete or unreadable elevation raster");
    }
    if (verified->metadata.empty) return rememberNoCoverage(cache, source, tile, stop);
    fs::rename(pending, output);
    if (const auto published = checks.renamed(output, *verified, netcdf, rawGridMemo(cache, source, tile, netcdf))) {
        return {output, *published};
    }
    if (auto replaced = cachedRaw(cache, source, tile, checks, stop)) return replaced;
    if (stop.stop_requested()) return {};
    throw std::runtime_error("The relief raster changed while entering the cache");
}

} // namespace

bool relief_detail::verifyRawReliefRaster(const fs::path& path, ReliefProvider provider) {
    RawGridChecks checks;
    return checks.inspect(path, provider, path.extension() == ".nc", {}, {}).has_value();
}

std::optional<VerticalDatum> usgsCatalogueDatum(std::string_view response) {
    if (response.empty() || response.size() > maxUsgsDatumBytes) return std::nullopt;
    const CPLErrorHandlerPusher quiet(CPLQuietErrorHandler);
    CPLJSONDocument document;
    if (!document.LoadMemory(reinterpret_cast<const GByte*>(response.data()), static_cast<int>(response.size()))) {
        return std::nullopt;
    }
    const auto root = document.GetRoot();
    if (root.GetType() != CPLJSONObject::Type::Object || root.GetObj("error").IsValid()) return std::nullopt;
    std::set<std::string, std::less<>> datums;
    const auto addDatum = [&](const CPLJSONObject& entry) {
        const auto field = entry.GetObj("VerticalDatum");
        if (field.GetType() != CPLJSONObject::Type::String) return false;
        const auto name = field.ToString();
        const auto first = name.find_first_not_of(" \t\r\n");
        if (first == std::string::npos) return false;
        datums.emplace(name.substr(first, name.find_last_not_of(" \t\r\n") + 1 - first));
        return true;
    };
    if (root.GetObj("features").IsValid()) {
        for (const auto& feature : root.GetArray("features")) {
            if (!addDatum(feature.GetObj("attributes"))) return std::nullopt;
        }
    } else {
        // Existing sidecars may store a single datum directly.
        addDatum(root);
    }
    if (datums.empty()) return std::nullopt;
    if (std::ranges::all_of(datums, [](const std::string& name) {
            return name.find("NAVD 88") != std::string::npos || name.find("NAVD88") != std::string::npos;
        })) {
        return VerticalDatum::navd88();
    }
    std::string names;
    for (const auto& name : datums) names += (names.empty() ? "" : ", ") + name;
    return VerticalDatum::unknown("3DEP " + names);
}

Bounds reliefTileBounds(ReliefTile tile) {
    const double span = worldWidth / (1 << tile.zoom);
    const double west = tile.x * span - worldWidth * 0.5;
    const double north = worldWidth * 0.5 - tile.y * span;
    return {west, north - span, west + span, north};
}

ReliefSelection selectReliefTiles(View view, Point logicalSize, unsigned prefetchNm) {
    if (!(view.metersPerPixel > 0) || !std::isfinite(view.metersPerPixel)) return {};
    auto centered = view;
    centered.center = {};
    const auto relative = viewportBounds(centered, displayedSize(view, logicalSize), 1);
    const auto zoom = reliefZoom(view.metersPerPixel, [&](int level) { return maximumTileCount(relative, level); });
    const Bounds footprint{relative.west + view.center.x, relative.south + view.center.y,
                           relative.east + view.center.x, relative.north + view.center.y};

    ReliefSelection selection{tilesIn(footprint, zoom), {}};
    const Point center{view.center.x / metersPerDegree, latitude(view.center.y)};
    sortByDistance(selection.visible, center);
    std::ranges::stable_sort(selection.visible, {}, [&](ReliefTile tile) {
        return screenDistance(view, reliefTileBounds(tile));
    });
    if (prefetchNm == 0) return selection;

    const double angularRadius = prefetchNm * 1852.0 / earthRadius;
    const auto nearby = prefetchExtent(view.center, angularRadius);
    const auto limit = 1 - std::cos(angularRadius);
    const std::set<ReliefTile> visible(selection.visible.begin(), selection.visible.end());
    const auto eligible = [&](ReliefTile tile) {
        return !visible.contains(tile) && distanceRank(tile, center) <= limit;
    };

    // Keep a small ring at the present resolution for the next pan. Use
    // coarser tiles for the full radius so a detailed harbour view does not
    // produce hundreds of background requests.
    const double span = worldWidth / (1 << zoom);
    const Bounds ring{std::max(nearby.west, footprint.west - span),
                      std::max(nearby.south, footprint.south - span),
                      std::min(nearby.east, footprint.east + span),
                      std::min(nearby.north, footprint.north + span)};
    selection.nearby = tilesIn(ring, zoom);
    std::erase_if(selection.nearby, [&](ReliefTile tile) { return !eligible(tile); });
    sortByDistance(selection.nearby, center);
    if (selection.nearby.size() > 8) selection.nearby.resize(8);

    int coarse = std::min(zoom, 7);
    while (coarse > 1 && tileRange(nearby, coarse).count() > maxVisible) --coarse;
    for (const auto tile : tilesIn(nearby, coarse)) {
        if (eligible(tile) && std::ranges::find(selection.nearby, tile) == selection.nearby.end()) {
            selection.nearby.push_back(tile);
        }
    }
    sortByDistance(selection.nearby, center);
    return selection;
}

namespace {

std::optional<ReliefRaster> describeReliefRaster(Source source, RawRaster raw, RawGridChecks& checks,
                                                 std::stop_token token, std::optional<VerticalDatum> usgsDatum = {}) {
    if (!raw.hasElevation() || token.stop_requested()) return {};
    const auto& provider = reliefProviderInfo(source);
    // The identity must name the raster that was verified, so check that it
    // is unchanged before and after hashing.
    const bool netcdf = raw.path.extension() == ".nc";
    const auto verified = [&] {
        chart::platform::FileInfo info {};
        const auto& expected = raw.grid.info;
        return chart::platform::lstat(raw.path, &info) == 0 && info.st_dev == expected.st_dev &&
               info.st_ino == expected.st_ino && info.st_size == expected.st_size &&
               info.st_mtim.tv_sec == expected.st_mtim.tv_sec && info.st_mtim.tv_nsec == expected.st_mtim.tv_nsec &&
               relief_detail::rasterSidecarIdentity(raw.path, netcdf) == raw.grid.sidecars;
    };
    if (!verified()) return {};
    auto identity = relief_detail::rasterIdentity(raw.path, netcdf, token);
    if (identity.empty() || !verified()) return {};
    VerticalDatum datum;
    if (source == Source::etopo) {
        datum = raw.grid.metadata.datum == GridDatum::egm2008 ? VerticalDatum::egm2008() :
            VerticalDatum::unknown("ETOPO without EGM2008 metadata");
    } else if (source == Source::usgs) {
        datum = usgsDatum.value_or(VerticalDatum::unknown("3DEP vertical datum not verified"));
    }
    if (source == Source::copernicus30 || source == Source::copernicus90) datum = VerticalDatum::egm2008();
    if (source == Source::bluetopo) datum = VerticalDatum::navd88();
    if (source == Source::srtm || source == Source::nasadem || source == Source::aw3d30) {
        datum = VerticalDatum::egm96();
    }
    if (source == Source::mapzen) datum = VerticalDatum::unknown("Mapzen mixed terrain references");
    if (source == Source::gebco) datum = VerticalDatum::regional("GEBCO:2026_NOMINAL_MSL");
    if (source == Source::ausBathyTopo) datum = VerticalDatum::regional("AUSBATHYTOPO:2023_NOMINAL_MSL");
    if (source == Source::noaaCrm) {
        switch (raw.grid.metadata.datum) {
            case GridDatum::egm2008: datum = VerticalDatum::egm2008(); break;
            case GridDatum::hawaiiMsl: datum = VerticalDatum::regional("NOAA:CRM:HAWAII_MSL"); break;
            case GridDatum::puertoRicoMsl: datum = VerticalDatum::regional("NOAA:CRM:PUERTO_RICO_MSL"); break;
            case GridDatum::unknown: return {};
        }
    }
    if (source == Source::pacificBathymetry) datum = VerticalDatum::unknown("Digital Earth Pacific optical depth");
    if (source == Source::ibcso) datum = VerticalDatum::regional("IBCSO:2025:NOMINAL_MSL");
    if (source == Source::ibcao) datum = VerticalDatum::regional("IBCAO:5.2:NOMINAL_MSL");
    if (source == Source::gmrt) datum = VerticalDatum::unknown("GMRT survey datum not verified");
    if (source == Source::emodnet) datum = VerticalDatum::regional("EMODNET:DTM2024_LAT");
    if (source == Source::chsNonna) datum = VerticalDatum::unknown("CHS NONNA local chart datum");
    if (source == Source::linzCoastal) datum = VerticalDatum::regional("LINZ:NZVD2016");
    const auto name = source == Source::etopo ? std::string{"ETOPO 2022"} :
        globalSource(source) ? std::string(provider.name) + ' ' + std::string(provider.version) :
        std::string(provider.name);
    auto preview = ReliefNativePreview::none;
    switch (source) {
        case Source::gebco:
        case Source::ausBathyTopo:
        case Source::noaaCrm:
        case Source::mapzen: preview = ReliefNativePreview::combined; break;
        case Source::pacificBathymetry: preview = ReliefNativePreview::estimatedCoastalWater; break;
        case Source::gmrt:
        case Source::ibcso:
        case Source::ibcao:
        case Source::emodnet: preview = ReliefNativePreview::surveyedWater; break;
        case Source::chsNonna:
        case Source::linzCoastal: preview = ReliefNativePreview::surveyedCoastalWater; break;
        default: break;
    }
    auto types = source == Source::gebco ? checks.gebcoTypes(raw.path, identity, token) : std::nullopt;
    return ReliefRaster{std::move(raw.path), provider.landOnly,
                        provider.landOnly ? ReliefRasterKind::landDem : ReliefRasterKind::regional,
                        std::move(datum), name, std::move(identity), {}, raw.grid.metadata.coverage,
                        preview, std::move(types)};
}

void downloadReliefRequests(const ReliefRequests& requests, const fs::path& cache, bool offline,
                            const ResourceManager* resources, const ReliefDownloadProgress& progress,
                            std::stop_token stop, const ReliefDownload& download, const ReliefDownload& metadata,
                            ReliefProviderSelection providers) {
    if (stop.stop_requested()) throw std::runtime_error("Relief download canceled");
    std::size_t total{};
    std::string capped;
    for (const auto source : sources) {
        const auto index = sourceIndex(source);
        total += requests.tiles[index].size();
        if (requests.capped[index]) {
            if (!capped.empty()) capped += ", ";
            capped += sourceName(source);
        }
    }
    if (!capped.empty()) {
        const auto message = "Relief request exceeds the tile limit for " + capped + ". Select a smaller area.";
        if (total == 0) throw std::invalid_argument(message);
        std::clog << message << '\n';
    }
    const auto metadataTransport = metadata ? metadata : ReliefDownload(downloadReliefMetadata);
    RegionalTerrainInventory inventory(cache, readableReliefProviders(providers));
    std::mutex results;
    std::size_t completed{};
    std::size_t failed{};
    std::string firstFailure;
    const auto fetch = [&](Source source, const std::vector<ReliefTile>& tiles) {
        RawGridChecks checks;
        const bool cop = source == Source::copernicus30 || source == Source::copernicus90;
        auto copernicus = cop ? std::make_unique<CopernicusRelief>() : nullptr;
        for (const auto tile : tiles) {
            if (stop.stop_requested()) return;
            const auto name = std::string(sourceName(source)) + ' ' + reliefTileLabel(tile);
            std::string status;
            bool failure = false;
            try {
                auto raster = cachedRaw(cache, source, tile, checks, stop);
                auto rasterSource = source;
                if (!raster) {
                    raster = completeCachedGlo30(cache, source, tile, checks, providers, stop);
                    if (raster) {
                        rasterSource = Source::copernicus30;
                        status = " covered by cached Copernicus GLO-30";
                    }
                }
                if (!raster && source == Source::gebco && providers == defaultReliefProviders()) {
                    const auto etopo = cachedRaw(cache, Source::etopo, tile, checks, stop);
                    if (etopo && etopo.grid.metadata.datum == GridDatum::egm2008) {
                        raster = etopo;
                        rasterSource = Source::etopo;
                        status = " covered by cached ETOPO 2022";
                    }
                }
                const auto hasMetadata = source != Source::usgs || (raster && cachedUsgsDatum(raster.path));
                if (raster && status.empty()) {
                    status = raster.grid.metadata.empty ? " no coverage (cached)" : " cached";
                }
                if (!raster && offline) throw std::runtime_error("no readable cached raster");
                if (!raster || (!offline && !hasMetadata)) {
                    std::optional<ResourceReservation> buffer;
                    if (resources) {
                        buffer = resources->reserve(ResourceKind::download, transferMemory(source), stop, Priority::visibleRelief);
                        if (!buffer) throw std::runtime_error("relief download memory budget is unavailable");
                    }
                    if (!raster) {
                        raster = fetchRaw(cache, source, tile, download, checks, copernicus.get(), providers, stop);
                        if (stop.stop_requested()) return;
                        if (raster.substitutedGlo30) rasterSource = Source::copernicus30;
                        status = raster.substitutedGlo30 ? " covered by cached Copernicus GLO-30" :
                            !raster.hasElevation() ? " no coverage" : " downloaded";
                    }
                    if (raster && !hasMetadata && !fetchUsgsDatums(raster.path, tile, metadataTransport, stop)) {
                        throw std::runtime_error("3DEP catalogue supplied no usable datum metadata");
                    }
                } else if (!hasMetadata) {
                    throw std::runtime_error("no usable cached 3DEP datum metadata");
                }
                if (!offline && source == Source::gebco && raster &&
                    raster.path == rawPath(cache, source, tile, ".nc")) {
                    // The optional source catalogue does not invalidate a usable elevation.
                    try {
                        const auto identity = relief_detail::rasterIdentity(raster.path, true, stop);
                        status += fetchGebcoTypes(raster.path, identity, tile, download, checks, stop) ?
                            "; source types stored" : "; source types unavailable";
                    } catch (const std::exception&) {
                        if (stop.stop_requested()) return;
                        status += "; source types unavailable";
                    }
                }
                if (auto input = describeReliefRaster(rasterSource, std::move(raster), checks, stop)) {
                    const RegionalReliefInputs discovered{tile, {{rasterSource, std::move(*input)}}};
                    (void)inventory.registerSources(std::span(&discovered, 1));
                }
            } catch (const std::exception& error) {
                if (stop.stop_requested()) return;
                failure = true;
                status += (status.empty() ? " failed (" : " but datum metadata failed (") +
                          std::string(error.what()) + ')';
            }
            const std::lock_guard lock(results);
            ++completed;
            if (failure && failed++ == 0) firstFailure = name + status;
            if (progress) progress(completed, total, name + status);
        }
    };
    // The viewer allows one transfer per relief provider at a time.
    std::vector<std::future<void>> downloads;
    for (std::size_t i = 0; i < sources.size(); ++i) {
        if (!requests.tiles[i].empty()) {
            downloads.push_back(std::async(std::launch::async, fetch, sources[i], std::cref(requests.tiles[i])));
        }
    }
    for (auto& task : downloads) task.get();
    if (stop.stop_requested()) throw std::runtime_error("Relief download canceled");
    (void)inventory.refresh(stop);
    if (failed != 0) {
        throw std::runtime_error(std::to_string(failed) + " of " + std::to_string(total) +
                                 " relief source requests incomplete. " + firstFailure);
    }
}

} // namespace

void downloadReliefRasters(Point center, double radiusNm, const fs::path& cache,
                           bool offline, const ResourceManager* resources, const ReliefDownloadProgress& progress,
                           std::stop_token stop, const ReliefDownload& download, const ReliefDownload& metadata,
                           ReliefProviderSelection providers) {
    if (!std::isfinite(center.x) || !std::isfinite(center.y) || !std::isfinite(radiusNm) ||
        std::abs(center.x) > 180 || std::abs(center.y) > maximumLatitude || radiusNm <= 0 || radiusNm > 500) {
        throw std::invalid_argument("Relief downloads require a valid map center and a radius from 0 to 500 NM");
    }
    const auto radius = radiusNm * 1852.0 / earthRadius;
    const auto extent = prefetchExtent(mercator(center.x, center.y), radius);
    const auto limit = 1 - std::cos(radius) + 8 * std::numeric_limits<double>::epsilon();
    const auto requests = reliefDownloadTiles(extent, center, providers, limit);
    downloadReliefRequests(requests, cache, offline, resources, progress, stop, download, metadata, providers);
}

void downloadReliefRasters(Bounds area, const fs::path& cache, bool offline, const ResourceManager* resources,
                           const ReliefDownloadProgress& progress, std::stop_token stop,
                           const ReliefDownload& download, const ReliefDownload& metadata,
                           ReliefProviderSelection providers) {
    if (!std::isfinite(area.west) || !std::isfinite(area.east) ||
        !std::isfinite(area.south) || !std::isfinite(area.north) ||
        std::abs(area.west) > 180 || std::abs(area.east) > 180 ||
        std::abs(area.south) > 90 || std::abs(area.north) > 90 || area.west == area.east ||
        area.south >= area.north) {
        throw std::invalid_argument("Relief bounds must be west,south,east,north in degrees");
    }
    // Mercator keeps an unwrapped X axis; wrapped tile IDs remain unique.
    if (area.east < area.west) area.east += 360;
    const auto start = mercator(area.west, area.south);
    const auto finish = mercator(area.east, area.north);
    const Bounds extent{start.x, start.y, finish.x, finish.y};
    if (extent.south >= extent.north || extent.west >= extent.east) {
        throw std::invalid_argument("Relief bounds outside the chart projection");
    }
    const auto requests = reliefDownloadTiles(extent, area.center(), providers);
    downloadReliefRequests(requests, cache, offline, resources, progress, stop, download, metadata, providers);
}

namespace {

struct ReliefCoverageTile {
    const Tile* tile;
    double shift;

    bool operator==(const ReliefCoverageTile&) const = default;
};

bool coveredByCharts(Bounds target, std::span<const ReliefCoverageTile> coverage, std::stop_token stop) {
    Bounds available;
    for (const auto& [tile, shift] : coverage) {
        if (stop.stop_requested()) return false;
        const Bounds shifted{tile->bounds.west + shift, tile->bounds.south,
                             tile->bounds.east + shift, tile->bounds.north};
        if (shifted.intersects(target)) available.merge(shifted);
    }
    if (!available.contains(target)) return false;
    // Stop when proving complete coverage would be expensive. The renderer
    // still masks regional detail with the exact chart fills in that case.
    constexpr std::size_t triangleLimit = 128;
    constexpr std::size_t scanLimit = 4096;
    std::size_t scanned{};
    const auto center = target.center();
    const Bounds local{target.west - center.x, target.south - center.y,
                       target.east - center.x, target.north - center.y};
    const std::unique_ptr<GEOSContextHandle_HS, decltype(&GEOS_finish_r)> context(GEOS_init_r(), GEOS_finish_r);
    if (!context) return false;
    const auto ctx = context.get();
    const auto destroy = [ctx](GEOSGeometry* geometry) { GEOSGeom_destroy_r(ctx, geometry); };
    using Geometry = std::unique_ptr<GEOSGeometry, decltype(destroy)>;
    std::vector<Geometry> triangles;

    for (const auto& [tile, shift] : coverage) {
        if (!tile->bounds.intersects({target.west - shift, target.south, target.east - shift, target.north})) {
            continue;
        }
        const Point offset{tile->origin.x + shift - center.x, tile->origin.y - center.y};
        for (std::size_t i = 0; i + 2 < tile->vertices.size(); i += 3) {
            if (++scanned > scanLimit) return false;
            const auto& a = tile->vertices[i];
            const auto& b = tile->vertices[i + 1];
            const auto& c = tile->vertices[i + 2];
            const Bounds box{offset.x + std::min({a.x, b.x, c.x}), offset.y + std::min({a.y, b.y, c.y}),
                             offset.x + std::max({a.x, b.x, c.x}), offset.y + std::max({a.y, b.y, c.y})};
            if (box.west >= local.east || box.east <= local.west ||
                box.south >= local.north || box.north <= local.south) continue;
            if (triangles.size() == triangleLimit) return false;
            const std::array coords{offset.x + a.x, offset.y + a.y, offset.x + b.x, offset.y + b.y,
                                    offset.x + c.x, offset.y + c.y, offset.x + a.x, offset.y + a.y};
            auto* sequence = GEOSCoordSeq_copyFromBuffer_r(ctx, coords.data(), 4, 0, 0);
            if (!sequence) return false;
            auto* ring = GEOSGeom_createLinearRing_r(ctx, sequence);
            if (!ring) return false;
            Geometry triangle(GEOSGeom_createPolygon_r(ctx, ring, nullptr, 0), destroy);
            if (!triangle) return false;
            triangles.push_back(std::move(triangle));
        }
    }
    if (triangles.empty()) return false;
    const Geometry region(GEOSGeom_createRectangle_r(ctx, local.west, local.south, local.east, local.north), destroy);
    if (!region) return false;
    if (triangles.size() == 1) return GEOSCovers_r(ctx, triangles.front().get(), region.get()) == 1;

    std::vector<GEOSGeometry*> parts;
    parts.reserve(triangles.size());
    for (auto& triangle : triangles) parts.push_back(triangle.release());
    const Geometry collection(GEOSGeom_createCollection_r(ctx, GEOS_MULTIPOLYGON, parts.data(),
        static_cast<unsigned int>(parts.size())), destroy);
    if (!collection) return false;
    const Geometry united(GEOSUnaryUnion_r(ctx, collection.get()), destroy);
    return united && GEOSCovers_r(ctx, united.get(), region.get()) == 1;
}

} // namespace

class ReliefLoader::Impl {
public:
    Impl(WorkerPool& preparation, fs::path cache, bool offline, bool viewportOnly, unsigned prefetchNm,
         std::function<void()> wake, ReliefRasterSource rasters, std::shared_ptr<ResourceManager> resources,
         bool cacheOnly = false)
        : preparation_(preparation), resources_(std::move(resources)), cache_(std::move(cache)), offline_(offline),
          viewportOnly_(viewportOnly), cacheOnly_(cacheOnly), prefetchNm_(viewportOnly ? 0 : prefetchNm),
          wake_(std::move(wake)), download_(std::move(rasters.download)), rasterRetry_(rasters.retry),
          enabledSources_(rasters.providers), avoidDuplicateGlobal_(rasters.providers == defaultReliefProviders()),
          prewarmHeightfields_(rasters.prewarmHeightfields) {
        readsSources_ = cacheOnly_ ? enabledSources_ : readableReliefProviders(enabledSources_);
        if (prewarmHeightfields_ || !viewportOnly_) {
            world_ = std::make_shared<WorldTerrainSource>(cache_, fs::path{}, resources_);
            store_ = std::make_shared<RegionalTerrainStore>(cache_, resources_);
            prewarmInventory_ = std::make_unique<RegionalTerrainInventory>(cache_, readsSources_);
        }
        if (!viewportOnly_) {
            background_ = std::jthread([this](std::stop_token stop) { prepareBackground(stop); });
        }
        for (std::size_t index = 0; index < sources.size(); ++index) {
            if (readsSources_[index]) downloaders_[index] = std::jthread([this, index](std::stop_token stop) { load(index, stop); });
        }
    }

    ~Impl() { cancel(); }

    void setCharts(std::span<const std::shared_ptr<const Chart>> charts) {
        if (std::ranges::equal(chartOwners_, charts)) return;
        const std::lock_guard lock(mutex_);
        cancelCoverageProof();
        chartOwners_.assign(charts.begin(), charts.end());
        coverageCharts_.clear();
        coverageCharts_.reserve(charts.size());
        for (const auto& chart : chartOwners_) {
            if (!chart || chart->rasterPage) continue;
            ChartTiles coverage{chart.get(), {}};
            for (const auto& tile : chart->tiles) {
                if (tile.layer == ChartLayer::coverage && tile.bounds.valid() && !tile.vertices.empty()) {
                    coverage.tiles.push_back(&tile);
                }
            }
            if (!coverage.tiles.empty()) coverageCharts_.push_back(std::move(coverage));
        }
        ++chartRevision_;
    }

    bool request(View view, Point size, Activity charts, bool enabled,
                 std::optional<std::span<const ReliefTile>> exactTiles = {}) {
        const ViewRequest request{view, size, charts, enabled, chartRevision_};
        {
            const std::lock_guard lock(mutex_);
            if (cancelled_ || (!exactTiles && lastRequest_ == request)) return false;
        }
        const terrain_trace::Scope trace("regional_acquisition_selection");
        auto selection = exactTiles ? ReliefSelection{{exactTiles->begin(), exactTiles->end()}, {}} :
            enabled ? selectReliefTiles(view, size, prefetchNm_) : ReliefSelection{};
        auto ids = selection.visible;
        ids.insert(ids.end(), selection.nearby.begin(), selection.nearby.end());
        std::ranges::sort(selection.visible);

        std::vector<ReliefCoverageTile> coverage;
        if (!ids.empty() && !coverageCharts_.empty() && !reliefIsPlanar(view.relief.mode) &&
            protectsNauticalCoverage(view)) {
            const ViewFootprint footprint(view, size, chartSymbolMarginPixels);
            std::vector<const ChartTiles*> active;
            active.reserve(coverageCharts_.size());
            for (const auto& chart : coverageCharts_) active.push_back(&chart);
            forEachVisibleTile(active, footprint, [&](std::size_t, const chart::Tile& tile, double shift) {
                coverage.push_back({&tile, shift});
            });
        }

        const std::lock_guard lock(mutex_);
        if (cancelled_) return false;
        const bool visibleChanged = visible_ != selection.visible;
        const bool chartSourcesChanged = !lastRequest_ || request.chartRevision != lastRequest_->chartRevision ||
            visibleCoverage_ != coverage;
        charts_ = charts;
        shown_ = enabled && usesRelief(view);
        if (ids != ids_ || visibleChanged) {
            std::map<ReliefTile, std::shared_ptr<Tile>> next;
            std::vector<std::shared_ptr<Tile>> ordered;
            ordered.reserve(ids.size());
            for (const auto id : ids) {
                const auto found = tiles_.find(id);
                auto tile = found == tiles_.end() ? std::make_shared<Tile>(id, readsSources_) : found->second;
                const bool onScreen = std::ranges::binary_search(selection.visible, id);
                if (viewportOnly_ && !onScreen && tile->visible) stopTransfers(*tile);
                deferred_.erase(id);
                tile->deferred = false;
                if (onScreen && !tile->visible && !cacheOnly_) {
                    for (std::size_t index = 0; index < tile->parts.size(); ++index) {
                        auto& part = tile->parts[index];
                        if (readsSources_[index] && part.phase == Phase::done &&
                            (part.cachedNoCoverage || (offline_ && part.rasters.empty()))) part.phase = Phase::unchecked;
                    }
                }
                tile->visible = onScreen;
                if (next.emplace(id, tile).second) ordered.push_back(std::move(tile));
            }
            // Keep running provider requests alive. Store only a tile id for
            // queued work outside the new viewport, then drain it in small groups.
            for (const auto& old : ordered_) {
                if (next.contains(old->id)) continue;
                if (viewportOnly_) {
                    stopDownloads(*old);
                } else if (!finished(*old)) {
                    if (std::ranges::any_of(old->parts, [](const Part& part) {
                        return part.phase == Phase::checking || part.phase == Phase::loading;
                    })) {
                        old->visible = old->charted = false;
                        old->deferred = true;
                        next.emplace(old->id, old);
                        ordered.push_back(old);
                    } else {
                        deferred_.insert(old->id);
                    }
                }
            }
            ids_ = std::move(ids);
            visible_ = std::move(selection.visible);
            tiles_ = std::move(next);
            ordered_ = std::move(ordered);
            terrainInputsDirty_ = true;
        }
        if (chartSourcesChanged) {
            for (const auto& tile : ordered_) {
                if (std::exchange(tile->charted, false)) terrainInputsDirty_ = true;
            }
            visibleCoverage_ = std::move(coverage);
        }
        if (visibleChanged || chartSourcesChanged) requestCoverageProof(view.center.x);
        lastRequest_ = request;
        if (viewportOnly_) {
            for (const auto& tile : ordered_) {
                if (!mayProbe(*tile)) stopDownloads(*tile);
                else if (!mayTransfer(*tile)) stopTransfers(*tile);
            }
            prioritizeVisibleTransfers();
        }
        if (visibleChanged || chartSourcesChanged) normalized_ = 0;
        publish();
        return visibleChanged;
    }

    void requestCachedTiles(std::span<const ReliefTile> tiles) {
        request({}, {1, 1}, Activity::idle, true, tiles);
    }

    std::optional<ReliefUpdate> take() {
        const std::lock_guard lock(mutex_);
        return std::exchange(update_, std::nullopt);
    }

    std::shared_ptr<const RegionalReliefCoverage> takeTerrainInputs() {
        const std::lock_guard lock(mutex_);
        applyCoverageProof();
        if (cancelled_ || !std::exchange(terrainInputsDirty_, false)) return {};
        auto coverage = std::make_shared<RegionalReliefCoverage>();
        coverage->reserve(ordered_.size());
        for (const auto& tile : ordered_) {
            if (tile->deferred) continue;
            auto entry = inputFor(*tile);
            if (entry.charted || !entry.rasters.empty()) coverage->push_back(std::move(entry));
        }
        if ((terrainInputs_ && *terrainInputs_ == *coverage) || (!terrainInputs_ && coverage->empty())) return {};
        terrainInputs_ = std::move(coverage);
        return terrainInputs_;
    }

    struct Prepared {
        bool normalized{};
        bool skipped{};
        std::string status;
        bool reused{};
        bool limited{};
        RegionalTerrainTile pending{};
    };

    void wait() {
        std::unique_lock lock(mutex_);
        changed_.wait(lock, [&] { return cancelled_ || ready(); });
        if (!cancelled_ && coverageResult_.valid()) {
            const auto result = coverageResult_;
            lock.unlock();
            result.wait();
            lock.lock();
            applyCoverageProof();
        }
        if (cancelled_ || !prewarmHeightfields_) return;
        const auto visible = visible_;
        RegionalReliefCoverage discovered;
        discovered.reserve(ordered_.size());
        for (const auto& tile : ordered_) discovered.push_back(inputFor(*tile));
        lock.unlock();
        for (const auto& input : discovered) {
            if (!input.rasters.empty()) prewarmIds_.insert(input.tile);
        }
        (void)prewarmInventory_->registerSources(discovered);
        if (cacheOnly_) return;
        flushInventory();
        const auto result = prepare(visible);
        lock.lock();
        normalized_ = std::ranges::count_if(result, &Prepared::normalized);
        publish();
    }

    void flushInventory() {
        try {
            (void)preparation_.submit(Priority::coarseTerrain, [this] {
                return prewarmInventory_->refresh(prewarmStop_.get_token());
            }).get();
        } catch (const std::exception& error) {
            std::clog << "Regional source catalogue: " << error.what() << '\n';
        }
    }

    std::vector<Prepared> prepare(std::span<const ReliefTile> ids) {
        RegionalReliefCoverage inputs;
        inputs.reserve(ids.size());
        for (const auto id : ids) {
            if (cacheOnly_ && !prewarmIds_.contains(id)) {
                inputs.push_back({id, {}, false});
            } else {
                inputs.push_back(prewarmInventory_->sources({id.zoom, id.x, id.y}));
            }
        }
        std::vector<Prepared> results(inputs.size());
        const auto stop = prewarmStop_.get_token();
        const auto submit = [&](RegionalReliefInputs input) {
            const auto hadRaw = prewarmIds_.contains(input.tile);
            return preparation_.submit(Priority::coarseTerrain,
                [world = world_, store = store_, input = std::move(input), stop, hadRaw] {
                    return prepareInput(*world, *store, input, hadRaw, stop);
                });
        };
        const auto persist = [&](std::span<Prepared> group) {
            std::vector<RegionalTerrainTile*> tiles;
            for (auto& result : group) {
                if (!result.pending.pendingGeneration.empty()) tiles.push_back(&result.pending);
            }
            if (tiles.empty()) return;
            preparation_.submit(Priority::coarseTerrain, [&, stop] {
                store_->persistPrepared(tiles, stop);
            }).get();
            for (auto& result : group) {
                if (!result.pending.tile) continue;
                result.normalized = result.pending.persisted;
                result.status = result.normalized ? "normalized terrain prepared" : "cannot persist normalized regional terrain";
                result.pending = {};
            }
        };
        std::vector<std::future<Prepared>> pending;
        const auto batchSize = std::min(std::max<std::size_t>(terrainPrepareBatchSize, preparation_.size()), maxVisible);
        pending.reserve(std::min(batchSize, inputs.size()));
        for (std::size_t first = 0; first < inputs.size(); first += batchSize) {
            const auto count = std::min(batchSize, inputs.size() - first);
            for (std::size_t index = 0; index < count; ++index) pending.push_back(submit(inputs[first + index]));
            for (std::size_t index = 0; index < count; ++index) results[first + index] = pending[index].get();
            pending.clear();
            persist(std::span(results).subspan(first, count));
        }
        // Concurrent raster reads can temporarily exhaust their working-memory budget.
        for (std::size_t index = 0; index < results.size() && !stop.stop_requested(); ++index) {
            if (!results[index].limited) continue;
            results[index] = submit(std::move(inputs[index])).get();
            persist(std::span(results).subspan(index, 1));
        }
        world_->flushPrepared(stop);
        return results;
    }

    void cancel() {
        const std::lock_guard lock(mutex_);
        if (std::exchange(cancelled_, true)) return;
        prewarmStop_.request_stop();
        background_.request_stop();
        cancelCoverageProof();
        for (const auto& tile : ordered_) stopDownloads(*tile);
        for (auto& worker : downloaders_) worker.request_stop();
        changed_.notify_all();
    }

private:
    // The coordinator owns no CPU slot while waiting. One low priority job
    // per anchor leaves the pool free to admit foreground work between jobs.
    // A cancelled queued job must not make shutdown wait for a busy worker.
    void prepareBackground(std::stop_token stop) {
        using namespace std::chrono_literals;
        try {
            auto cached = cachedReliefTiles(cache_, readsSources_, stop);
            const std::lock_guard lock(mutex_);
            toPrepare_.merge(cached);
        } catch (const std::exception& error) {
            if (!stop.stop_requested()) std::clog << "Relief cache scan: " << error.what() << '\n';
        }
        RawGridChecks checks(true);
        std::unique_lock lock(mutex_);
        ReliefTile cursor{};
        while (changed_.wait(lock, stop, [&] { return !toPrepare_.empty(); }) && !stop.stop_requested()) {
            // Give other anchors a turn while one is waiting for memory.
            auto next = toPrepare_.upper_bound(cursor);
            if (next == toPrepare_.end()) next = toPrepare_.begin();
            const auto id = cursor = *next;
            toPrepare_.erase(next);
            lock.unlock();
            auto work = std::make_shared<std::packaged_task<bool()>>([&, id] {
                const TerrainTileId target{id.zoom, id.x, id.y};
                const terrain_trace::Scope trace("background_relief_prepare", target);
                RegionalReliefInputs discovered{id, {}, false};
                for (const auto source : sources) {
                    if (stop.stop_requested()) return true;
                    if (!readsSources_[sourceIndex(source)]) continue;
                    auto raw = cachedRaw(cache_, source, id, checks, stop);
                    if (!raw.hasElevation()) continue;
                    auto datum = source == Source::usgs ? cachedUsgsDatum(raw.path) : std::optional<VerticalDatum>{};
                    if (auto raster = describeReliefRaster(source, std::move(raw), checks, stop, std::move(datum))) {
                        discovered.rasters.emplace_back(source, std::move(*raster));
                    }
                }
                if (discovered.rasters.empty() || stop.stop_requested()) return true;
                (void)prewarmInventory_->registerSources(std::span(&discovered, 1));
                (void)prewarmInventory_->refresh(stop);
                auto result = prepareInput(*world_, *store_, prewarmInventory_->sources(target), true, stop);
                if (result.limited) return false;
                if (!result.pending.pendingGeneration.empty()) {
                    std::array group{&result.pending};
                    store_->persistPrepared(group, stop);
                    result.normalized = result.pending.persisted;
                }
                if (result.normalized) terrain_trace::instant("background_relief_ready", target, result.reused);
                return true;
            });
            auto result = work->get_future();
            auto job = preparation_.tryPostTracked(Priority::nearbyChart, [work] { (*work)(); });
            work.reset();
            bool retry = !job;
            if (job) {
                const std::stop_callback cancel(stop, [&] { preparation_.cancelQueued(*job); });
                try {
                    retry = !result.get();
                } catch (const ResourcePressure&) {
                    retry = true;
                } catch (const std::exception& error) {
                    if (!stop.stop_requested()) std::clog << "Background relief " << reliefTileLabel(id)
                                                         << ": " << error.what() << '\n';
                }
            }
            lock.lock();
            if (retry && !stop.stop_requested()) {
                toPrepare_.insert(id);
                changed_.wait_for(lock, stop, 250ms, [] { return false; });
            }
        }
    }

    void requestCoverageProof(double viewX) {
        cancelCoverageProof();
        if (visible_.empty() || visibleCoverage_.empty()) return;

        coverageStop_ = {};
        const auto stop = coverageStop_.get_token();
        const auto answer = std::make_shared<std::promise<std::vector<ReliefTile>>>();
        coverageJob_ = preparation_.tryPostTracked(Priority::shownRelief,
            [owners = chartOwners_, coverage = visibleCoverage_, tiles = visible_, viewX, stop, answer,
             wake = wake_, wakeGate = coverageWakeGate_] {
                // The owners retain the immutable tiles across deactivation.
                (void)owners;
                std::vector<ReliefTile> covered;
                try {
                    for (const auto id : tiles) {
                        if (stop.stop_requested()) break;
                        auto target = reliefTileBounds(id);
                        const auto shift = std::round((viewX - target.center().x) / worldWidth) * worldWidth;
                        target.west += shift;
                        target.east += shift;
                        if (coveredByCharts(target, coverage, stop)) covered.push_back(id);
                    }
                } catch (const std::bad_alloc&) {
                    covered.clear();
                }
                answer->set_value(std::move(covered));
                const std::lock_guard lock(*wakeGate);
                if (wake && !stop.stop_requested()) wake();
            });
        if (coverageJob_) coverageResult_ = answer->get_future().share();
    }

    void applyCoverageProof() {
        if (!coverageResult_.valid() || coverageResult_.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
            return;
        }
        const auto& covered = coverageResult_.get();
        for (const auto id : covered) {
            if (auto found = tiles_.find(id); found != tiles_.end() && !std::exchange(found->second->charted, true)) {
                terrainInputsDirty_ = true;
                if (viewportOnly_) stopTransfers(*found->second);
            }
        }
        coverageResult_ = {};
        coverageJob_.reset();
        publish();
    }

    void cancelCoverageProof() {
        {
            const std::lock_guard lock(*coverageWakeGate_);
            coverageStop_.request_stop();
        }
        if (const auto job = std::exchange(coverageJob_, std::nullopt)) preparation_.cancelQueued(*job);
        coverageResult_ = {};
    }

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

    static RegionalReliefInputs inputFor(const Tile& tile) {
        RegionalReliefInputs input{tile.id, {}, tile.charted};
        for (std::size_t index = sources.size(); index > 0; --index) {
            for (const auto& raster : tile.parts[index - 1].rasters) {
                input.rasters.push_back(raster);
            }
        }
        return input;
    }

    static Prepared prepareInput(WorldTerrainSource& world, RegionalTerrainStore& store,
                                 const RegionalReliefInputs& input, bool hadRaw, std::stop_token stop) {
        if (stop.stop_requested()) return {.status = "cancelled"};
        if (!regionalTerrainRaster(input)) {
            return {.skipped = hadRaw, .status = hadRaw ? "no eligible regional heightfield input" : "no readable cached source"};
        }
        try {
            const TerrainTileId id{input.tile.zoom, input.tile.x, input.tile.y};
            const auto base = world.load(id, stop, true);
            if (!base) return {.status = "world terrain fallback is unavailable"};
            auto result = store.load(*base, input, stop, true);
            if (stop.stop_requested()) return {.status = "cancelled"};
            if (!result.tile) return {.skipped = true, .status = "no eligible observations on the heightfield lattice"};
            if (result.cached) return {.normalized = true, .status = "normalized terrain cached", .reused = true};
            if (result.pendingGeneration.empty()) return {.status = "cannot persist normalized regional terrain"};
            return {.status = {}, .pending = std::move(result)};
        } catch (const ResourcePressure& error) {
            return {.status = error.what(), .limited = true};
        } catch (const std::exception& error) {
            return {.status = error.what()};
        }
    }

    bool active(const Tile& tile) const {
        const auto current = tiles_.find(tile.id);
        return current != tiles_.end() && current->second.get() == &tile;
    }

    bool ready() const {
        return std::ranges::all_of(visible_, [&](ReliefTile id) {
            const auto& tile = *tiles_.at(id);
            return std::ranges::all_of(tile.parts, [&](const auto& part) {
                return part.phase == Phase::done || (tile.charted && part.phase == Phase::missing);
            });
        });
    }

    static bool finished(const Tile& tile) {
        return std::ranges::all_of(tile.parts, [](const Part& part) {
            return part.phase == Phase::done && !part.retry;
        });
    }

    void refillDeferred() {
        std::erase_if(ordered_, [&](const auto& tile) {
            if (!tile->deferred || !finished(*tile)) return false;
            tiles_.erase(tile->id);
            return true;
        });
        while (!deferred_.empty() && ordered_.size() < ids_.size() + maxVisible) {
            const auto id = *deferred_.begin();
            deferred_.erase(deferred_.begin());
            auto tile = std::make_shared<Tile>(id, readsSources_);
            tile->deferred = true;
            tiles_.emplace(id, tile);
            ordered_.push_back(std::move(tile));
        }
    }

    void publish() {
        if (!viewportOnly_) refillDeferred();
        const auto limited = std::ranges::count_if(visible_, [&](ReliefTile id) {
            const auto& tile = *tiles_.at(id);
            return !tile.charted && std::ranges::any_of(tile.parts, &Part::resourceLimited);
        });
        ReliefUpdate result{visible_, ready(), static_cast<std::size_t>(limited), normalized_};
        const bool statusChanged = !status_ || *status_ != result;
        if (statusChanged) {
            status_ = result;
            update_ = std::move(result);
        }
        changed_.notify_all();
        if (wake_ && (statusChanged || terrainInputsDirty_)) wake_();
    }

    bool mayTransfer(const Tile& tile) const {
        // A coverage proof affects portrayal only in the interactive viewer.
        // Let pending transfers yield to visible chart work without aborting
        // in-flight HTTP requests every time the camera moves.
        if (!viewportOnly_) return charts_ != Activity::visible;
        return !tile.charted && transferMayRun(tile.visible ? Activity::visible : Activity::background, charts_);
    }

    bool mayProbe(const Tile& tile) const { return !viewportOnly_ || (tile.visible && shown_) || mayTransfer(tile); }

    static void stopDownloads(Tile& tile) {
        for (auto& part : tile.parts) part.stop.request_stop();
    }

    static void stopTransfers(Tile& tile) {
        for (auto& part : tile.parts) if (part.phase == Phase::loading) part.stop.request_stop();
    }

    void prioritizeVisibleTransfers() const {
        for (std::size_t index = 0; index < sources.size(); ++index) {
            bool needsProbe = false, needsDownload = false;
            for (const auto& tile : ordered_) {
                if (!tile->visible || !mayProbe(*tile)) continue;
                const auto phase = tile->parts[index].phase;
                needsProbe |= phase == Phase::unchecked;
                needsDownload |= phase == Phase::missing && mayTransfer(*tile);
            }
            if (!needsProbe && !needsDownload) continue;
            for (const auto& tile : ordered_) {
                auto& job = tile->parts[index];
                if ((job.phase == Phase::loading && (needsProbe || !tile->visible)) ||
                    (job.phase == Phase::checking && !tile->visible)) job.stop.request_stop();
            }
        }
    }

    // Tiles left without a raster ask again once `retrying`. The tile asked
    // longest ago goes first, so one that keeps failing does not hold back
    // the others.
    std::shared_ptr<Tile> nextPart(std::size_t source, bool retrying) const {
        if (!readsSources_[source]) return {};
        return nextTransfer(retrying, [source](const Tile& tile) -> const Part& { return tile.parts[source]; },
            [&](const Tile& tile) {
                if (!avoidDuplicateGlobal_ || source != sourceIndex(Source::gebco) ||
                    tile.parts[source].phase == Phase::unchecked) return true;
                const auto& etopo = tile.parts[sourceIndex(Source::etopo)];
                return etopo.phase != Phase::unchecked && etopo.phase != Phase::checking;
            });
    }

    std::shared_ptr<Tile> nextGebcoTypes(std::size_t index) const {
        for (const auto& tile : ordered_) {
            const auto& global = tile->parts[index];
            if (!tile->visible || !mayTransfer(*tile) || global.phase != Phase::done ||
                !global.sourceTypesPending) continue;
            const auto hasMarinePreview = std::ranges::any_of(tile->parts, [](const auto& part) {
                return std::ranges::any_of(part.rasters, [](const auto& raster) {
                    return isMarinePreview(raster.raster().nativePreview);
                });
            });
            if (hasMarinePreview) return tile;
        }
        return {};
    }

    void skipDuplicateGlobal(Tile& tile) const {
        if (!avoidDuplicateGlobal_ || !tile.parts[sourceIndex(Source::etopo)].verifiedExact) return;
        auto& gebco = tile.parts[sourceIndex(Source::gebco)];
        if (gebco.phase == Phase::missing) gebco.phase = Phase::done;
    }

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

    void load(std::size_t index, std::stop_token shutdown) {
        HttpFetchSession connections;
        using Clock = std::chrono::steady_clock;
        const Source source = sources[index];
        const bool cop = source == Source::copernicus30 || source == Source::copernicus90;
        auto copernicus = cop ? std::make_unique<CopernicusRelief>() : nullptr;
        RawGridChecks checks(true);
        std::unique_lock lock(mutex_);
        std::shared_ptr<Tile> tile;
        bool warned = false;
        unsigned failedTransfers{}, memoryDeferrals{};
        Clock::time_point retryAfter{}, typesRetryAfter{};
        const bool optionalTypes = source == Source::gebco && enabledSources_[index] && !offline_ && !viewportOnly_;
        const auto backoff = [&] {
            const auto exponent = std::min(3u, failedTransfers);
            retryAfter = Clock::now() + rasterRetry_ * (1 << exponent);
            failedTransfers = exponent + 1;
        };
        for (;;) {
            bool fetchingTypes = false;
            const auto pick = [&] {
                const auto now = Clock::now();
                tile = nextPart(index, now >= retryAfter);
                fetchingTypes = false;
                if (tile) return true;
                if (!optionalTypes || now < typesRetryAfter) return false;
                tile = nextGebcoTypes(index);
                fetchingTypes = static_cast<bool>(tile);
                return fetchingTypes;
            };
            // While downloads are failing, wake when the retry delay has passed.
            const auto now = Clock::now();
            auto wakeAt = Clock::time_point::max();
            if (now < retryAfter) wakeAt = retryAfter;
            if (optionalTypes && now < typesRetryAfter) wakeAt = std::min(wakeAt, typesRetryAfter);
            if (!cacheOnly_ && shown_) wakeAt = std::min(wakeAt, now + sourceRefreshInterval);
            const auto readyOrActive = [&] { return pick() || (!cacheOnly_ && shown_); };
            if (wakeAt != Clock::time_point::max()) changed_.wait_until(lock, shutdown, wakeAt, pick);
            else changed_.wait(lock, shutdown, readyOrActive);
            if (shutdown.stop_requested()) return;
            if (!tile) continue;
            auto& part = tile->parts[index];
            const bool refreshing = part.phase == Phase::done && !part.retry && !fetchingTypes;
            const bool checking = part.phase == Phase::unchecked || refreshing;
            part.phase = checking ? Phase::checking : Phase::loading;
            part.stop = std::stop_source{};
            const auto token = part.stop.get_token();
            const std::stop_callback cancelJob(shutdown, [source = part.stop]() mutable { source.request_stop(); });
            const bool available = enabledSources_[index] && admitsDownload(source, tile->id);
            const bool onScreen = tile->visible;
            const bool recheckingNoCoverage = checking && part.cachedNoCoverage;
            const auto id = tile->id;
            const auto requested = sourceTile(source, id);
            if (fetchingTypes) {
                const auto path = rawPath(cache_, source, requested, ".nc");
                const auto raster = std::ranges::find(part.rasters, path, &RegionalReliefRaster::path);
                const auto identity = raster == part.rasters.end() ? std::string{} : raster->raster().identity;
                lock.unlock();
                std::optional<GebcoTypeIdentifiers> types;
                try {
                    std::optional<ResourceReservation> buffer;
                    if (resources_) buffer = resources_->tryReserve(ResourceKind::download, transferMemory(source),
                                                                    Priority::nearbyChart);
                    if (!identity.empty() && (!resources_ || buffer)) {
                        types = fetchGebcoTypes(path, identity, requested, download_, checks, token);
                    }
                } catch (const std::exception&) {
                    // Optional metadata never invalidates the height already presented.
                }
                lock.lock();
                if (shutdown.stop_requested()) return;
                if (!active(*tile)) continue;
                part.phase = Phase::done;
                if (!token.stop_requested() && !types) {
                    ++part.sourceTypeAttempts;
                    typesRetryAfter = Clock::now() + rasterRetry_;
                }
                part.sourceTypesPending = !types && part.sourceTypeAttempts < 2;
                if (types) {
                    const auto prior = std::ranges::find(part.rasters, path, &RegionalReliefRaster::path);
                    if (prior != part.rasters.end() && prior->raster().gebcoTypes != types) {
                        auto replacement = prior->raster();
                        replacement.gebcoTypes = std::move(types);
                        *prior = {source, std::move(replacement)};
                        if (!viewportOnly_) toPrepare_.insert(requested);
                        terrainInputsDirty_ = true;
                    }
                }
                publish();
                continue;
            }
            const bool fetching = available && !checking && Clock::now() >= retryAfter;
            if (fetching) part.asked = Clock::now();
            lock.unlock();
            RawRaster raster;
            std::vector<ReliefRaster> rasters;
            bool exact = false;
            bool exactChecked = false;
            bool cachedNoCoverage = false;
            bool unverified = false;
            bool etopoVerified = false;
            bool failed = false;
            bool resourceLimited = false;
            const terrain_trace::Scope trace(checking ? "regional_raw_cache_probe" : "regional_source_acquisition",
                                             TerrainTileId{id.zoom, id.x, id.y});
            try {
                if (checking) {
                    raster = cachedRaw(cache_, source, id, checks, token);
                    if (!cacheOnly_ && !raster.hasElevation() && requested != id) {
                        if (auto shared = cachedRaw(cache_, source, requested, checks, token); shared) {
                            raster = std::move(shared);
                        }
                    }
                    // A negative entry settles this download, but cannot
                    // stand in for an elevation tile during fallback searches.
                    exactChecked = static_cast<bool>(raster);
                    exact = raster.hasElevation();
                    cachedNoCoverage = exactChecked && !exact;
                    etopoVerified = source == Source::etopo && exact && raster.grid.metadata.datum == GridDatum::egm2008;
                    if (!cacheOnly_ && !exact && onScreen) {
                        auto parent = requested;
                        while (parent.zoom > 1 && !raster.hasElevation() && !token.stop_requested()) {
                            parent = {parent.zoom - 1, parent.x / 2, parent.y / 2};
                            raster = cachedRaw(cache_, source, parent, checks, token);
                        }
                    }
                } else if (fetching) {
                    std::optional<ResourceReservation> buffer;
                    if (resources_) {
                        // This is a dedicated provider thread. A short cancellable
                        // wait avoids losing a visible transfer to a busy chart
                        // worker. Prefetch must never queue ahead of visible work.
                        buffer = onScreen
                            ? resources_->reserve(ResourceKind::download, transferMemory(source), token,
                                                  Priority::visibleRelief, std::chrono::milliseconds(100))
                            : resources_->tryReserve(ResourceKind::download, transferMemory(source), Priority::nearbyChart);
                    }
                    if (!resources_ || buffer) {
                        memoryDeferrals = 0;
                        raster = fetchRaw(cache_, source, requested, download_, checks, copernicus.get(), enabledSources_, token);
                        cachedNoCoverage = raster && !raster.hasElevation();
                    } else if (!token.stop_requested()) {
                        failed = true;
                        resourceLimited = true;
                        // Memory can become available as soon as another tile
                        // finishes. Keep network failure backoff independent.
                        const auto delay = std::chrono::milliseconds(250 * (1 << memoryDeferrals));
                        memoryDeferrals = std::min(3U, memoryDeferrals + 1);
                        retryAfter = Clock::now() + std::min(rasterRetry_, Clock::duration(delay));
                    }
                } else {
                    // A download failed moments ago: go ahead without the raster for now.
                    failed = available;
                }
                const auto add = [&](RawRaster raw) {
                    if (!raw.hasElevation() || token.stop_requested()) return;
                    std::optional<VerticalDatum> datum;
                    if (source == Source::usgs) {
                        datum = fetching ? fetchUsgsDatums(raw.path, requested, downloadReliefMetadata, token) :
                                           cachedUsgsDatum(raw.path);
                        if (!datum && fetching) {
                            failed = true;
                            backoff();
                        } else if (!datum) unverified = exact;
                    }
                    if (auto input = describeReliefRaster(source, std::move(raw), checks, token, std::move(datum))) {
                        rasters.push_back(std::move(*input));
                    }
                };
                if (!exact && (cachedNoCoverage || recheckingNoCoverage || (checking && offline_)) &&
                    !cacheOnly_ && onScreen && requested.zoom < 18) {
                    for (auto& finer : cachedFinerRasters(cache_, source, requested, checks, token)) {
                        add(std::move(finer));
                    }
                }
                // The GLO-30 worker owns its cache and labels its elevations
                // even if that crop also makes the GLO-90 transfer redundant.
                if (raster && !raster.substitutedGlo30) add(std::move(raster));
            } catch (const std::exception& error) {
                if (!token.stop_requested()) {
                    failed = !checking;
                    if (!checking) backoff();
                    if (!warned) {
                        std::cerr << "Relief " << sourceName(source) << ": " << error.what() << '\n';
                        warned = true;
                    }
                }
            }
            if (fetching && !failed && !token.stop_requested()) failedTransfers = 0;
            lock.lock();
            if (shutdown.stop_requested()) return;
            if (!active(*tile)) continue;
            if (token.stop_requested()) {
                part.phase = checking ? Phase::unchecked : Phase::missing;
                publish();
                continue;
            }
            if ((cachedNoCoverage || (checking && offline_)) && !cacheOnly_ &&
                !onScreen && tile->visible && rasters.empty()) {
                // The offscreen probe did not search for ancestors or children.
                part.phase = Phase::unchecked;
                continue;
            }
            if ((!rasters.empty() || checking) &&
                !std::ranges::equal(part.rasters, rasters, {}, &RegionalReliefRaster::raster)) {
                std::vector<RegionalReliefRaster> records;
                records.reserve(rasters.size());
                for (auto& raster : rasters) records.emplace_back(source, std::move(raster));
                part.rasters = std::move(records);
                if (!viewportOnly_ && !part.rasters.empty()) toPrepare_.insert(requested);
                terrainInputsDirty_ = true;
                terrain_trace::instant("regional_raw_sources_published", TerrainTileId{id.zoom, id.x, id.y},
                                       static_cast<std::int64_t>(part.rasters.size()));
            }
            const auto missingExact = !exactChecked || unverified;
            const bool mayFetchReplacement = !refreshing || (part.verifiedExact && part.rasters.empty());
            const bool missing = available && !offline_ && checking && missingExact && mayFetchReplacement;
            part.nextCheck = Clock::now() + sourceRefreshInterval;
            part.phase = missing ? Phase::missing : Phase::done;
            part.retry = failed && !missing;
            part.cachedNoCoverage = cachedNoCoverage;
            part.resourceLimited = resourceLimited;
            if (optionalTypes && !missing) {
                const auto exactPath = rawPath(cache_, source, requested, ".nc");
                const auto matching = std::ranges::find(part.rasters, exactPath, &RegionalReliefRaster::path);
                part.sourceTypesPending = matching != part.rasters.end() &&
                    !matching->raster().gebcoTypes && part.sourceTypeAttempts < 2;
            }
            if (checking) part.verifiedExact = etopoVerified;
            skipDuplicateGlobal(*tile);
            publish();
        }
    }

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

ReliefLoader::ReliefLoader(WorkerPool& preparation, fs::path cacheDirectory,
                           bool offline, bool viewportOnly, unsigned prefetchNm,
                           std::function<void()> wake, ReliefRasterSource rasters,
                           std::shared_ptr<ResourceManager> resources)
    : impl_(std::make_unique<Impl>(preparation, std::move(cacheDirectory), offline, viewportOnly, prefetchNm,
                                  std::move(wake), std::move(rasters), std::move(resources))) {}

ReliefLoader::~ReliefLoader() = default;

void ReliefLoader::setCharts(std::span<const std::shared_ptr<const Chart>> charts) { impl_->setCharts(charts); }

bool ReliefLoader::requestViewport(View view, Point logicalSize, Activity charts, bool enabled) {
    return impl_->request(view, logicalSize, charts, enabled);
}

std::optional<ReliefUpdate> ReliefLoader::take() { return impl_->take(); }
std::shared_ptr<const RegionalReliefCoverage> ReliefLoader::takeTerrainInputs() { return impl_->takeTerrainInputs(); }
void ReliefLoader::wait() { impl_->wait(); }

ReliefPreparationResult prepareCachedRelief(WorkerPool& preparation, const fs::path& cache,
    std::shared_ptr<ResourceManager> resources,
    const ReliefDownloadProgress& progress, std::stop_token stop, ReliefProviderSelection providers) {
    const auto cached = cachedReliefTiles(cache, providers, stop);
    const auto checkStop = [&] {
        if (stop.stop_requested()) throw std::runtime_error("Cached relief preparation canceled");
    };
    checkStop();
    if (cached.empty()) return {};
    const std::vector<ReliefTile> tiles(cached.begin(), cached.end());
    ReliefLoader::Impl loader(preparation, cache, true, true, 0, {},
        {.providers = providers, .prewarmHeightfields = true}, resources, true);
    const std::stop_callback cancel(stop, [&loader] { loader.cancel(); });
    const auto batchSize = std::min(std::max<std::size_t>(terrainPrepareBatchSize, preparation.size()), maxVisible);
    ReliefPreparationResult outcome{.total = tiles.size()};
    for (std::size_t first = 0; first < tiles.size(); first += batchSize) {
        loader.requestCachedTiles(std::span(tiles).subspan(first, std::min(batchSize, tiles.size() - first)));
        loader.wait();
        checkStop();
    }
    loader.flushInventory();
    for (std::size_t first = 0; first < tiles.size();) {
        const auto batch = std::span(tiles).subspan(first, std::min(batchSize, tiles.size() - first));
        checkStop();
        const auto results = loader.prepare(batch);
        for (std::size_t index = 0; index < batch.size(); ++index) {
            const auto& result = results[index];
            outcome.ready += result.normalized;
            outcome.reused += result.reused;
            outcome.built += result.normalized && !result.reused;
            outcome.skipped += result.skipped;
            outcome.failed += !result.normalized && !result.skipped;
            if (progress) progress(first + index + 1, tiles.size(), reliefTileLabel(batch[index]) + ' ' + result.status);
        }
        checkStop();
        first += batch.size();
    }
    return outcome;
}

} // namespace chart
