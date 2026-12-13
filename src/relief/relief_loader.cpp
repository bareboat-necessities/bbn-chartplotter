/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "relief/relief_loader.hpp"
#include "charts/dataset_generation.hpp"
#include "charts/charts.hpp"
#include "charts/inventory_store.hpp"
#include "core/navigation.hpp"
#include "downloader/downloads.hpp"
#include "relief/auxiliary_relief.hpp"
#include "relief/gebco_grid.hpp"
#include "relief/ibcao_relief.hpp"
#include "relief/regional_relief.hpp"
#include "relief/enc_relief.hpp"
#include "relief/netcdf_extent.hpp"
#include "relief/noaa_crm_relief.hpp"
#include "relief/pacific_relief.hpp"
#include "relief/raster_sidecars.hpp"
#include "relief/relief_cache.hpp"
#include "relief/relief_profile.hpp"
#include "scheduler/worker_pool.hpp"
#include "scheduler/resource_manager.hpp"
#include "terrain/elevation_raster.hpp"
#include "terrain/regional_terrain.hpp"
#include "terrain/regional_terrain_store.hpp"
#include "terrain/terrain_source.hpp"
#include "util/cache_file.hpp"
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
#include <numeric>
#include <cpl_json.h>
#include <gdal_priv.h>
#include <ogr_api.h>
#include <ogr_geometry.h>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string_view>
#include <syncstream>
#include <system_error>
#include <thread>

#include <sys/stat.h>
#include <tuple>

namespace chart {
namespace {

namespace fs = std::filesystem;
constexpr double radians = std::numbers::pi / 180.0;

std::string_view datumModelIdentity(const std::shared_ptr<const VerticalDatumModel>& model) {
    return model ? std::string_view(model->identity()) : "none";
}
constexpr auto meshCacheDirectory = "relief-mesh-v7";
constexpr double earthRadius = 6371008.8;
constexpr std::size_t maxVisible = 24;
constexpr std::size_t maxUsgsDatumBytes = 64 * 1024;

// Status I/O uses the existing low-priority pool. A queued job owns this
// writer and its generation leases independently of the viewport and loader.
class ReliefInventory : public std::enable_shared_from_this<ReliefInventory> {
public:
    ReliefInventory(WorkerPool& preparation, fs::path cache)
        : preparation_(preparation), database_(std::move(cache) / "chart-inventory.sqlite") {}

    void set(std::shared_ptr<const DatasetGeneration> generation, ReliefState state, std::string_view detail) {
        if (!generation) return;
        const std::lock_guard lock(mutex_);
        const auto previous = std::ranges::find_if(pending_, [&](const auto& item) {
            return item.generation->version() == generation->version();
        });
        if (previous != pending_.end()) {
            previous->state = state;
            previous->detail = detail;
        } else {
            // Diagnostics cannot hold an unbounded number of generations
            // when the user browses faster than storage accepts writes.
            if (pending_.size() == 128) pending_.pop_front();
            pending_.push_back({std::move(generation), state, std::string(detail)});
        }
        if (!scheduled_) schedule();
    }

    void wait() {
        std::unique_lock lock(mutex_);
        changed_.wait(lock, [&] { return !scheduled_; });
    }

private:
    struct Change {
        std::shared_ptr<const DatasetGeneration> generation;
        ReliefState state;
        std::string detail;
    };

    void schedule() {
        scheduled_ = true;
        try {
            preparation_.post(Priority::nearbyChart, [self = shared_from_this()] { self->flush(); });
        } catch (const std::exception&) {
            scheduled_ = false;
            pending_.clear();
            changed_.notify_all();
        }
    }

    void flush() {
        std::deque<Change> batch;
        {
            const std::lock_guard lock(mutex_);
            batch.swap(pending_);
        }
        try {
            if (!store_) store_.emplace(database_);
            for (const auto& change : batch) {
                store_->recordRelief(change.generation->version(), {change.state, "viewport", change.detail});
            }
        } catch (const std::exception& error) {
            std::clog << "Relief inventory status: " << error.what() << '\n';
        }
        const std::lock_guard lock(mutex_);
        if (!pending_.empty()) schedule();
        else {
            scheduled_ = false;
            changed_.notify_all();
        }
    }

    WorkerPool& preparation_;
    fs::path database_;
    std::optional<InventoryStore> store_;
    std::mutex mutex_;
    std::condition_variable changed_;
    std::deque<Change> pending_;
    bool scheduled_{};
};

int meshIntervals(ReliefTile tile) {
    // Keep the interior grid proportional to the detail visible at this
    // scale. ENC rings and observations refine it independently.
    if (tile.zoom >= 17) return 128;
    if (tile.zoom >= 14) return 96;
    if (tile.zoom >= 10) return 64;
    if (tile.zoom >= 7) return 48;
    return 32;
}

bool offshoreRasterOnly(const ReliefMeshInputs& input) {
    return input.enc.empty() && !input.rasters.empty() &&
           (offshoreRasterInputs(input.rasters, input.rasters.front().datum) ||
            std::ranges::all_of(input.rasters, [](const auto& raster) {
                return raster.nativePreview != ReliefNativePreview::none;
            }));
}

bool coastalPreviewOnly(const ReliefMeshInputs& input) {
    return input.enc.empty() && !input.rasters.empty() &&
        std::ranges::all_of(input.rasters, [](const ReliefRaster& raster) {
            return raster.nativePreview == ReliefNativePreview::surveyedCoastalWater ||
                   raster.nativePreview == ReliefNativePreview::estimatedCoastalWater;
        });
}

using EncReliefKey = std::tuple<std::string, fs::path, std::optional<std::size_t>, std::string, std::string,
                               std::optional<ReliefTile>>;

bool normalizedReliefSource(const EncReliefCell& cell) {
    return cell.generation && !cell.generation->featureDatabase().empty();
}

EncReliefKey encReliefKey(const EncReliefCell& cell, std::optional<ReliefTile> tile) {
    if (normalizedReliefSource(cell)) {
        const auto& version = cell.generation->version();
        return {cell.name, version.source, {}, version.member, version.fingerprint, tile};
    }
    return {cell.name, cell.source.path, cell.source.archiveIndex, {}, cell.source.fingerprint, tile};
}

auto detailResolution(const EncReliefCell& cell) {
    const auto scale = cell.compilationScale ? cell.compilationScale : std::numeric_limits<std::uint32_t>::max();
    return std::pair{scale, -static_cast<int>(cell.usageBand)};
}

auto detailRank(const EncReliefCell& cell) {
    return std::pair{detailResolution(cell), std::string_view(cell.name)};
}

Bounds segmentBounds(const ReliefContourSegment& segment) {
    Bounds bounds;
    bounds.include(segment.start);
    bounds.include(segment.end);
    return bounds;
}

struct ChartCoverage {
    OGRGeometryUniquePtr geometry;
    OGRPreparedGeometryUniquePtr index;
    Bounds bounds;
    double worldOffset{};
    bool coversTile{};

    bool intersects(OGRGeometry& other) const {
        return index ? OGRPreparedGeometryIntersects(index.get(), OGRGeometry::ToHandle(&other)) != 0
                     : geometry->Intersects(&other);
    }

    bool covers(Point point) const {
        if (point.x < bounds.west || point.x > bounds.east || point.y < bounds.south || point.y > bounds.north) {
            return false;
        }
        OGRPoint candidate(point.x - worldOffset, point.y);
        return intersects(candidate);
    }
};

std::optional<ChartCoverage> chartCoverage(std::span<const unsigned char> wkb, Bounds tile) {
    OGRGeometry* result{};
    if (wkb.empty() || OGRGeometryFactory::createFromWkb(wkb.data(), nullptr, &result, wkb.size()) != OGRERR_NONE) {
        return std::nullopt;
    }
    OGRGeometryUniquePtr geometry(result);
    if (!geometry || geometry->IsEmpty()) return std::nullopt;
    OGREnvelope envelope;
    geometry->getEnvelope(&envelope);
    const double center = (envelope.MinX + envelope.MaxX) * 0.5;
    const double offset = std::round((tile.center().x - center) / worldWidth) * worldWidth;
    const Bounds bounds{envelope.MinX + offset, envelope.MinY, envelope.MaxX + offset, envelope.MaxY};
    if (!tile.intersects(bounds)) return std::nullopt;
    OGRPreparedGeometryUniquePtr index(OGRCreatePreparedGeometry(OGRGeometry::ToHandle(geometry.get())));
    bool coversTile = false;
    if (index && bounds.contains(tile)) {
        OGRLinearRing ring;
        ring.addPoint(tile.west - offset, tile.south);
        ring.addPoint(tile.east - offset, tile.south);
        ring.addPoint(tile.east - offset, tile.north);
        ring.addPoint(tile.west - offset, tile.north);
        ring.closeRings();
        OGRPolygon rectangle;
        rectangle.addRing(&ring);
        coversTile = OGRPreparedGeometryContains(index.get(), OGRGeometry::ToHandle(&rectangle)) != 0;
    }
    return ChartCoverage{std::move(geometry), std::move(index), bounds, offset, coversTile};
}

void appendUncovered(ReliefContourSegment segment, std::span<const ChartCoverage> masks,
                     std::vector<ReliefContourSegment>& output, std::stop_token stop) {
    const auto bounds = segmentBounds(segment);
    for (std::size_t i = 0; i < masks.size(); ++i) {
        if (stop.stop_requested()) return;
        const auto& mask = masks[i];
        if (!bounds.intersects(mask.bounds)) continue;
        OGRLineString line;
        line.addPoint(segment.start.x - mask.worldOffset, segment.start.y);
        line.addPoint(segment.end.x - mask.worldOffset, segment.end.y);
        // A finer chart often contains the complete coarser shoreline.
        // Its prepared index can prove the difference empty without computing an overlay.
        if (mask.index && OGRPreparedGeometryContains(mask.index.get(), OGRGeometry::ToHandle(&line))) return;
        if (!mask.intersects(line)) continue;
        OGRGeometryUniquePtr difference(line.Difference(mask.geometry.get()));
        if (!difference) continue;
        const auto append = [&](const auto& visit, const OGRGeometry& part) -> void {
            const auto type = wkbFlatten(part.getGeometryType());
            if (type == wkbLineString) {
                const auto& remaining = *part.toLineString();
                for (int p = 1; p < remaining.getNumPoints(); ++p) {
                    if (stop.stop_requested()) return;
                    const Point start{remaining.getX(p - 1) + mask.worldOffset, remaining.getY(p - 1)};
                    const Point end{remaining.getX(p) + mask.worldOffset, remaining.getY(p)};
                    appendUncovered({start, end, segment.elevation}, masks.subspan(i + 1), output, stop);
                }
            } else if (type == wkbMultiLineString || type == wkbGeometryCollection) {
                for (const auto* child : *part.toGeometryCollection()) visit(visit, *child);
            }
        };
        append(append, *difference);
        return;
    }
    output.push_back(segment);
}

double latitude(double y) {
    return std::atan(std::sinh(y / (metersPerDegree / radians))) / radians;
}

Bounds geographic(Bounds bounds) {
    return {bounds.west / metersPerDegree, latitude(bounds.south),
            bounds.east / metersPerDegree, latitude(bounds.north)};
}

std::vector<unsigned char> unsupportedWater(const EncReliefData& cell, Bounds limit,
        const ReliefMeshInputs& inputs, std::vector<ReliefProvenance>& issues, ResourceReservation& work,
        std::stop_token stop) {
    const auto& regions = cell.observations().datumRegions;
    OGRMultiPolygon unavailable;
    std::map<std::string, unsigned, std::less<>> unsupported;
    for (const auto& region : regions) {
        if (stop.stop_requested()) return {};
        if (region.datum == inputs.frame) continue;
        if (!work.tryGrow(region.wkb.size() * 4)) throw ResourcePressure("Relief unresolved datum geometry");
        OGRGeometry* decoded{};
        if (OGRGeometryFactory::createFromWkb(region.wkb.data(), nullptr, &decoded, region.wkb.size()) != OGRERR_NONE) {
            throw std::runtime_error("Cannot read the charted datum-region geometry");
        }
        const OGRGeometryUniquePtr geometry(decoded);
        OGREnvelope extent;
        geometry->getEnvelope(&extent);
        const auto shift = std::round((limit.center().x - (extent.MinX + extent.MaxX) * 0.5) / worldWidth) * worldWidth;
        const Bounds box{std::max(limit.west, extent.MinX + shift), std::max(limit.south, extent.MinY),
                         std::min(limit.east, extent.MaxX + shift), std::min(limit.north, extent.MaxY)};
        if (!box.valid()) continue;
        const auto area = geographic(box);
        const auto covers = [&](double west, double east) {
            return inputs.model->covers(region.datum, inputs.frame, west, area.south, east, area.north);
        };
        if (inputs.model && region.datum.known()) {
            if (area.west < -180 && covers(area.west + 360, 180) && covers(-180, area.east)) continue;
            if (area.east > 180 && covers(area.west, 180) && covers(-180, area.east - 360)) continue;
            if (area.west >= -180 && area.east <= 180 && covers(area.west, area.east)) continue;
        }
        const auto append = [&](const auto& visit, const OGRGeometry& part) -> void {
            const auto type = wkbFlatten(part.getGeometryType());
            if (type == wkbPolygon) {
                if (unavailable.addGeometry(&part) != OGRERR_NONE) {
                    throw std::runtime_error("Cannot retain an unresolved chart datum region");
                }
            } else if (type == wkbMultiPolygon || type == wkbGeometryCollection) {
                for (const auto* component : *part.toGeometryCollection()) visit(visit, *component);
            }
        };
        append(append, *geometry);
        ++unsupported[region.datum.id];
    }
    if (unavailable.IsEmpty() || stop.stop_requested()) return {};
    const OGRGeometryUniquePtr merged(unavailable.UnionCascaded());
    if (!merged || merged->IsEmpty()) throw std::runtime_error("Cannot combine unresolved chart datum regions");
    std::vector<unsigned char> wkb(merged->WkbSize());
    if (merged->exportToWkb(wkbNDR, wkb.data()) != OGRERR_NONE) {
        throw std::runtime_error("Cannot encode unresolved chart datum regions");
    }
    for (const auto& [datum, omitted] : unsupported) {
        const auto label = datum.empty() ? "unresolved sounding datum area" :
            "unsupported " + VerticalDatum{datum}.name() + " sounding datum area";
        issues.push_back({cell.name + " " + cell.datums.edition + " " + label, datum,
            DatumStatus::unavailable, 0, omitted, std::numeric_limits<float>::quiet_NaN()});
    }
    return wkb;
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
    // Neighboring mesh tiles share one worldwide grid crop at source scale.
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
        static_cast<GDALDataset*>(GDALOpenEx(path.c_str(), GDAL_OF_RASTER | GDAL_OF_READONLY,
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
    // A pure elevation band with no missing samples can be warped as a
    // constant coverage band when none of its heights can enter the mesh.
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
    struct stat info{};
    std::string sidecars;
    GridMetadata metadata{};
};

// Each provider's transfer thread remembers recent results, including broken
// entries, until the actual file changes. Panning should not rescan the grid.
class RawGridChecks {
public:
    // The viewer and the mesh preparation command may reuse verification
    // from a previous process. An explicit raw download/check always reads
    // the grid and leaves the disposable mesh directory untouched.
    explicit RawGridChecks(bool useMemos = false) : useMemos_(useMemos) {}

    std::optional<RawGrid> inspect(const fs::path& path, Source source, bool netcdf, const fs::path& memo,
                                  std::stop_token stop) {
        struct stat info {};
        if (stop.stop_requested() || ::lstat(path.c_str(), &info) != 0 ||
            !S_ISREG(info.st_mode) || info.st_size < 4) return {};
        const auto sidecars = relief_detail::rasterSidecarIdentity(path, netcdf);
        const auto found = std::ranges::find(entries_, path, &Entry::path);
        if (found != entries_.end() && sameFile(found->info, info) && found->sidecars == sidecars) {
            return inspectResult(info, sidecars, found->metadata);
        }
        const auto stored = useMemos_ && !memo.empty() ? memoMetadata(memo, info, sidecars) : std::nullopt;
        const auto metadata = stored ? stored : readableRawGrid(path, source, netcdf, info.st_size, !sidecars.empty(), stop);
        struct stat after {};
        if (stop.stop_requested() || ::lstat(path.c_str(), &after) != 0 || !sameFile(info, after) ||
            sidecars != relief_detail::rasterSidecarIdentity(path, netcdf)) return {};
        remember(path, info, sidecars, metadata);
        const auto result = inspectResult(info, sidecars, metadata);
        if (result) {
            if (stored) markCacheEntryUsed(memo);
            else storeMemo(memo, *result);
        }
        return result;
    }

    std::optional<RawGrid> renamed(const fs::path& path, const RawGrid& grid, bool netcdf, const fs::path& memo) {
        struct stat info {};
        // A rename can change ctime; check the published inode, size and mtime
        // before carrying the verification result to its new cache path.
        if (::lstat(path.c_str(), &info) != 0 || !S_ISREG(info.st_mode) || !sameData(info, grid.info)) return {};
        if (grid.sidecars != relief_detail::rasterSidecarIdentity(path, netcdf)) return {};
        const RawGrid published{info, grid.sidecars, grid.metadata};
        remember(path, info, grid.sidecars, grid.metadata);
        storeMemo(memo, published);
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
        struct stat info;
        std::string sidecars;
        std::optional<GridMetadata> metadata;
    };

    struct TypeEntry {
        fs::path path;
        std::string heightIdentity;
        std::string typeIdentity;
        bool valid;
    };

    void remember(const fs::path& path, const struct stat& info, const std::string& sidecars,
                  std::optional<GridMetadata> metadata) {
        const auto found = std::ranges::find(entries_, path, &Entry::path);
        if (found != entries_.end()) entries_.erase(found);
        if (entries_.size() == 64) entries_.pop_front();
        entries_.push_back({path, info, sidecars, metadata});
    }

    static std::optional<RawGrid> inspectResult(const struct stat& info, const std::string& sidecars,
                                                std::optional<GridMetadata> metadata) {
        if (!metadata) return {};
        return RawGrid{info, sidecars, *metadata};
    }

    static bool sameData(const struct stat& a, const struct stat& b) {
        return a.st_ino == b.st_ino && a.st_dev == b.st_dev && a.st_size == b.st_size &&
               a.st_mtim.tv_sec == b.st_mtim.tv_sec && a.st_mtim.tv_nsec == b.st_mtim.tv_nsec;
    }

    static bool sameFile(const struct stat& a, const struct stat& b) {
        return sameData(a, b) && a.st_ctim.tv_sec == b.st_ctim.tv_sec && a.st_ctim.tv_nsec == b.st_ctim.tv_nsec;
    }

    static std::string memoStamp(const struct stat& info, const std::string& sidecars) {
        return std::to_string(info.st_dev) + ':' + std::to_string(info.st_ino) + ':' + relief_detail::fileIdentity(info) + sidecars + '\n';
    }

    static std::optional<GridMetadata> memoMetadata(const fs::path& memo, const struct stat& info,
                                              const std::string& sidecars) {
        try {
            const auto bytes = readWholeFile(memo, 256);
            const std::string_view text(reinterpret_cast<const char*>(bytes.data()), bytes.size());
            const auto stamp = memoStamp(info, sidecars);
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

    void storeMemo(const fs::path& memo, const RawGrid& grid) const {
        if (!useMemos_ || memo.empty()) return;
        auto body = memoStamp(grid.info, grid.sidecars);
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
    return cache / meshCacheDirectory / (std::string(netcdf ? "raw-grid-v2-" : "raw-grid-v3-") +
        std::string(reliefProviderCacheKey(source)) + '-' +
        std::to_string(tile.zoom) + '-' + std::to_string(tile.x) + '-' + std::to_string(tile.y) +
        (netcdf ? ".nc.memo" : ".tif.memo"));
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
        struct stat info{};
        std::error_code error;
        const auto modified = fs::last_write_time(marker, error);
        if (!error && fs::file_time_type::clock::now() - modified <= std::chrono::days(7) &&
            ::lstat(marker.c_str(), &info) == 0 && S_ISREG(info.st_mode) && info.st_size == 1) {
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
    const auto& text = component.native();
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

std::set<ReliefTile> cachedReliefTiles(const fs::path& cache, std::stop_token stop) {
    std::set<ReliefTile> result;
    RawGridChecks checks(true);
    for (const auto source : sources) {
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
        if (!mkdtemp(pattern.data())) {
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
    const double pad = (bounds.east - bounds.west) / meshIntervals(tile) * halo;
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
                if (!raster) {
                    raster = completeCachedGlo30(cache, source, tile, checks, providers, stop);
                    if (raster) status = " covered by cached Copernicus GLO-30";
                }
                if (!raster && source == Source::gebco && providers == defaultReliefProviders()) {
                    const auto etopo = cachedRaw(cache, Source::etopo, tile, checks, stop);
                    if (etopo && etopo.grid.metadata.datum == GridDatum::egm2008) {
                        raster = etopo;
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
                        const auto identity = relief_detail::fileIdentity(raster.grid.info) + raster.grid.sidecars;
                        status += fetchGebcoTypes(raster.path, identity, tile, download, checks, stop) ?
                            "; source types stored" : "; source types unavailable";
                    } catch (const std::exception&) {
                        if (stop.stop_requested()) return;
                        status += "; source types unavailable";
                    }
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

VerticalDatum reliefFrame(std::span<const ReliefMeshInputs::Layer> cells) {
    for (const auto& cell : cells) {
        if (cell.data && !cell.data->datums.soundings.empty() && cell.data->datums.soundings.front().known()) {
            return cell.data->datums.soundings.front();
        }
    }
    // Only undocumented datums: keep the finest chart's relief in its own
    // frame; no other source can be related to it.
    for (const auto& cell : cells) {
        if (cell.data && !cell.data->datums.soundings.empty()) return cell.data->datums.soundings.front();
    }
    return VerticalDatum::egm2008();
}

bool ReliefMeshInputs::operator==(const ReliefMeshInputs& other) const {
    return sameFrame(other) && rasters == other.rasters && enc == other.enc;
}

bool ReliefMeshInputs::sameFrame(const ReliefMeshInputs& other) const {
    return frame == other.frame && datumModelIdentity(model) == datumModelIdentity(other.model);
}

bool RegionalReliefInputs::operator==(const RegionalReliefInputs& other) const {
    return tile == other.tile && rasters == other.rasters && frame == other.frame && charted == other.charted &&
        datumModelIdentity(model) == datumModelIdentity(other.model);
}

std::optional<std::string> ReliefMeshInputs::cacheKey(ReliefTile tile, int gridIntervals) const {
    std::ostringstream key;
    key.imbue(std::locale::classic());
    key << RELIEF_MESH_VERSION << '|' << tile.zoom << ',' << tile.x << ',' << tile.y << '|' << gridIntervals
        << "|frame=" << frame.id << "|model=" << (model ? model->identity() : "none");
    // Only these inputs can produce a simplified mesh, including in a native fallback frame.
    if (offshoreRasterOnly(*this)) {
        key << (rasters.size() == 1 ? "|offshore-lod-3" : "|offshore-mosaic-lod-1");
    }
    for (const auto& raster : rasters) {
        if (raster.identity.empty()) return std::nullopt;
        key << '|' << raster.path.string() << ':' << raster.identity << ':' << raster.datum.id << ':'
                << raster.landOnly << ':' << static_cast<int>(raster.kind);
        if (!raster.footprint.empty()) key << ':' << raster.footprint.string();
        if (raster.nativePreview != ReliefNativePreview::none) {
            key << ":native-preview-v3:" << static_cast<int>(raster.nativePreview);
        }
        if (isSurveyPreview(raster.nativePreview)) key << ":survey-halo-3-distance-3";
        if (raster.nativePreview == ReliefNativePreview::estimatedCoastalWater) key << ":estimated-coastal-halo-3-v2";
        if (raster.gebcoTypes) {
            key << ":gebco-tid-v1:" << raster.gebcoTypes->path.string() << ':' << raster.gebcoTypes->identity;
        }
    }
    for (const auto& layer : enc) {
        if (!layer.data || layer.data->cacheKey.empty()) return std::nullopt;
        key << '|' << layer.resolution.first << ',' << layer.resolution.second << ':' << layer.data->cacheKey << ':'
            << layer.data->datums.depthRaster.id;
        for (const auto& datum : layer.data->datums.soundings) key << ':' << datum.id;
    }
    return key.str();
}

std::string ReliefDatumSummary::text() const {
    if (frames.empty()) return {};
    std::string result = "Relief datum ";
    for (std::size_t i = 0; i < frames.size(); ++i) result += (i ? ", " : "") + frames[i];
    if (omitted > 0) {
        result += " | some elevations lack a datum conversion (" + std::to_string(omitted) + " tile" +
                  (omitted == 1 ? ")" : "s)");
    }
    if (mixedFrameEdges > 0) {
        result += " | " + std::to_string(mixedFrameEdges) + " shared edge" +
                  (mixedFrameEdges == 1 ? " uses" : "s use") + " different datum frames";
    }
    if (const auto incomplete = std::ranges::count_if(boundaries, [](const auto& edge) {
            return edge.status != ReliefBoundaryStatus::unrelatedDatums;
        }); incomplete > 0) {
        result += " | " + std::to_string(incomplete) + " incomplete terrain edge" + (incomplete == 1 ? "" : "s");
    }
    return result;
}

class ReliefLoader::Impl {
public:
    Impl(WorkerPool& preparation, fs::path cacheDirectory, bool offline, bool viewportOnly, unsigned prefetchNm,
         std::function<void()> wake, ReliefDatumSource datums, ReliefRasterSource rasters,
         std::shared_ptr<ResourceManager> resources, bool cacheOnly = false)
        : preparation_(preparation), resources_(std::move(resources)), cache_(std::move(cacheDirectory)), offline_(offline), viewportOnly_(viewportOnly),
          prefetchNm_(viewportOnly ? 0 : prefetchNm), cacheOnly_(cacheOnly), wake_(std::move(wake)), fixedModel_(std::move(datums.fixed)),
          localModel_(std::move(datums.local)), vdatumRetry_(datums.vdatumRetry),
          download_(std::move(rasters.download)),
          rasterRetry_(rasters.retry), enabledSources_(rasters.providers),
          avoidDuplicateGlobal_(rasters.providers == defaultReliefProviders()),
          publishTerrainInputs_(rasters.publishTerrainInputs || rasters.useTerrainHeightfield),
          useTerrainHeightfield_(std::move(rasters.useTerrainHeightfield)),
          cachedWorld_(rasters.prewarmHeightfields ? std::make_unique<WorldTerrainSource>(cache_, fs::path{}, resources_) : nullptr),
          cachedTerrain_(cache_, resources_),
          separations_(cache_ / "vdatum-v2", datums.vdatumRequests, std::move(datums.vdatum),
                       std::move(datums.vdatumPolicy), resources_),
          inventory_(std::make_shared<ReliefInventory>(preparation_, cache_)), preparationJobs_(preparation_.size()) {
        readsSources_ = enabledSources_;
        if (cacheOnly_) readsSources_.fill(true);
        if (readsSources_[sourceIndex(Source::gebco)]) readsSources_[sourceIndex(Source::etopo)] = true;
        for (std::size_t i = 0; i < sources.size(); ++i) {
            if (readsSources_[i]) downloaders_[i] = std::jthread([this, i](std::stop_token stop) { load(i, stop); });
        }
        datumLoader_ = std::jthread([this](std::stop_token stop) { loadDatums(stop); });
    }

    ~Impl() {
        cancel();
        std::unique_lock lock(mutex_);
        changed_.wait(lock, [&] { return preparing_ == 0 && !stitching_; });
    }

    bool request(View view, Point size, Activity charts, bool enabled, std::span<const EncReliefCell> cells,
                 std::optional<std::uint64_t> generation,
                 std::optional<std::span<const ReliefTile>> exactTiles = {}) {
        const relief_profile::Scope timer(relief_profile::Stage::viewportUpdate);
        relief_profile::count(relief_profile::Counter::viewportUpdates);
        const auto resources = resources_ ? resources_->snapshot() : ResourceSnapshot{};
        const bool pressured = resources_ && resources.pressured();
        const ViewRequest request{view, size, charts, enabled, pressured, cells.data(), cells.size(), generation};
        {
            const std::lock_guard lock(mutex_);
            if (cancelled_) return false;
            if (!exactTiles && (generation || cells.empty()) && lastRequest_ == request) {
                if (retryBlockedResources(resources)) {
                    schedulePreparation();
                    changed_.notify_all();
                }
                return false;
            }
        }
        const auto selection = exactTiles ? ReliefSelection{{exactTiles->begin(), exactTiles->end()}, {}} :
                              enabled ? selectReliefTiles(view, size, prefetchNm_) : ReliefSelection{};
        std::vector<ReliefTile> ids = selection.visible;
        ids.insert(ids.end(), selection.nearby.begin(), selection.nearby.end());
        const std::lock_guard lock(mutex_);
        if (cancelled_) return false;
        lastRequest_ = request;
        const bool wasPreparing = mayPrepare();
        charts_ = charts;
        const bool shown = enabled && usesRelief(view);
        const bool shownChanged = shown != shown_;
        shown_ = shown;
        if (!enabled || (wasPreparing && !mayPrepare())) {
            stitchStop_.request_stop();
            for (const auto& tile : ordered_) tile->prepareStop.request_stop();
            for (const auto& cell : enc_) cell->stop.request_stop();
            cancelQueuedWork();
        } else if (shownChanged) {
            for (const auto job : preparationJobs_) if (job) preparation_.prioritize(*job, reliefPriority());
            if (stitchJob_) preparation_.prioritize(*stitchJob_, reliefPriority());
        }
        auto visible = selection.visible;
        std::ranges::sort(visible);
        const bool changed = visible_ != visible;
        const bool previewChanged = updateLevelPreview(visible, cells, generation, shownChanged);
        if (ids != ids_ || changed) {
            std::map<ReliefTile, std::shared_ptr<Tile>> next;
            std::vector<std::shared_ptr<Tile>> ordered;
            ordered.reserve(ids.size());
            for (const auto id : ids) {
                const auto found = tiles_.find(id);
                auto tile = found == tiles_.end() ? std::make_shared<Tile>(id, readsSources_) : found->second;
                const bool onScreen = std::ranges::binary_search(visible, id);
                if (!onScreen && tile->visible) {
                    tile->prepareStop.request_stop();
                    stopTransfers(*tile);
                }
                if (onScreen && !tile->visible && !cacheOnly_) {
                    for (std::size_t index = 0; index < tile->parts.size(); ++index) {
                        auto& part = tile->parts[index];
                        if (readsSources_[index] && part.phase == Phase::done &&
                            (part.cachedNoCoverage || (offline_ && part.rasters.empty()))) {
                            part.phase = Phase::unchecked;
                        }
                    }
                }
                tile->visible = onScreen;
                next.emplace(id, tile);
                ordered.push_back(std::move(tile));
            }
            for (const auto& old : ordered_) {
                if (!next.contains(old->id)) {
                    stopDownloads(*old);
                    old->prepareStop.request_stop();
                }
            }
            ids_ = std::move(ids);
            visible_ = std::move(visible);
            tiles_ = std::move(next);
            ordered_ = std::move(ordered);
            terrainInputsChanged();
        }
        std::size_t evicted = 0;
        for (const auto& tile : ordered_) {
            if (tile->visible) {
                tile->distance = screenDistance(view, reliefTileBounds(tile->id));
            } else if (pressured && tile->mesh) {
                evictRetainedMesh(*tile);
                ++evicted;
            }
            if (!mayProbe(*tile)) stopDownloads(*tile);
            else if (!mayTransfer(*tile)) stopTransfers(*tile);
        }
        if (evicted) resources_->recordEvictions(evicted);
        // Nearer the middle of the screen first, then finer charts.
        struct Candidate {
            double distance;
            const EncReliefCell* cell;
            std::optional<ReliefTile> partition;
        };
        const auto order = [](const Candidate& item) {
            const auto& cell = *item.cell;
            return std::tuple<double, decltype(detailRank(cell)), const fs::path&, const std::optional<std::size_t>&,
                              std::optional<ReliefTile>>{
                item.distance, detailRank(cell), cell.source.path, cell.source.archiveIndex, item.partition};
        };
        const auto distance = [&](const EncReliefCell& cell, std::optional<ReliefTile> partition) {
            return screenDistance(view, partition ? reliefTileBounds(*partition) : cell.bounds);
        };
        auto oldEnc = std::exchange(enc_, {});
        std::vector<Bounds> changedEnc;
        bool partsChanged = false;
        if (enabled && !changed && generation && generation == scan_.generation && cells.data() == scan_.cells &&
            cells.size() == scan_.count) {
            // The same sources touch the same tiles: only their order can change.
            std::vector<Candidate> parts;
            parts.reserve(oldEnc.size());
            for (const auto& part : oldEnc) {
                parts.push_back({distance(part->cell, part->partition), &part->cell, part->partition});
            }
            std::vector<std::size_t> sorted(oldEnc.size());
            std::iota(sorted.begin(), sorted.end(), std::size_t{});
            std::ranges::sort(sorted, {}, [&](std::size_t i) { return order(parts[i]); });
            for (const auto i : sorted) {
                enc_.push_back(oldEnc[i]);
                enc_.back()->distance = parts[i].distance;
            }
        } else if (enabled) {
            relief_profile::count(relief_profile::Counter::sourceScans, cells.size());
            scan_ = {cells.data(), cells.size(), generation};
            std::vector<Candidate> candidates;
            for (const auto& cell : cells) {
                if (!cell.bounds.valid()) continue;
                for (const auto tile : visible_) {
                    if (!intersects(cell.bounds, tile)) continue;
                    if (normalizedReliefSource(cell)) {
                        candidates.push_back({distance(cell, tile), &cell, tile});
                    } else {
                        candidates.push_back({distance(cell, {}), &cell, {}});
                        break;
                    }
                }
            }
            std::ranges::sort(candidates, {}, order);
            std::map<EncReliefKey, std::shared_ptr<EncPart>> retained;
            for (const auto& part : oldEnc) retained.emplace(part->key, part);
            std::set<EncReliefKey> selected;
            std::size_t kept = 0;
            for (const auto& [candidateDistance, candidate, partition] : candidates) {
                const auto& cell = *candidate;
                auto key = encReliefKey(cell, partition);
                if (!selected.insert(key).second) continue;
                if (const auto found = retained.find(key); found != retained.end()) {
                    enc_.push_back(std::move(found->second));
                    retained.erase(found);
                    ++kept;
                } else {
                    enc_.push_back(std::make_shared<EncPart>(cell, partition));
                    observeRelief(*enc_.back(), ReliefState::pending, "Viewport relief requested");
                    changedEnc.push_back(partition ? reliefTileBounds(*partition) : cell.bounds);
                }
                enc_.back()->distance = candidateDistance;
            }
            for (const auto& [key, part] : retained) {
                const auto stillVisible = part->cell.generation && std::ranges::any_of(enc_, [&](const auto& item) {
                    return item->cell.generation && item->cell.generation->version() == part->cell.generation->version();
                });
                retireRelief(*part, !stillVisible);
                changedEnc.push_back(part->partition ? reliefTileBounds(*part->partition) : part->cell.bounds);
            }
            partsChanged = kept != oldEnc.size() || enc_.size() != oldEnc.size();
        } else {
            scan_ = {};
            for (const auto& part : oldEnc) retireRelief(*part);
            partsChanged = !oldEnc.empty();
        }
        for (const auto& tile : ordered_) {
            if (!std::ranges::any_of(changedEnc, [&](Bounds bounds) { return intersects(bounds, tile->id); })) {
                continue;
            }
            tile->input.reset();
            recheckDatum(*tile);
            const auto& input = inputs(*tile);
            if (input.rasters.empty() && input.enc.empty()) {
                tile->prepareStop.request_stop();
                holdMesh(*tile, {});
                tile->prepared = {};
                tile->datum = {};
                tile->cachedResult = {};
                tile->fallbackMesh = false;
                tile->preparationFailed = false;
                tile->rejected.reset();
                tile->resourceBlock.reset();
            }
        }
        if (!changedEnc.empty()) terrainInputsChanged();
        retryBlockedResources(resources);
        prioritizeVisibleTransfers();
        // Changes to source or tile priority alone do not change the displayed terrain.
        if (changed || partsChanged || previewChanged) publish();
        scheduleStitch();
        schedulePreparation();
        changed_.notify_all();
        return changed;
    }

    void requestCachedTiles(std::span<const ReliefTile> tiles, std::span<const EncReliefCell> cells) {
        const auto bounds = tiles.empty() ? Bounds{} : reliefTileBounds(tiles.front());
        View view{{0, 0}, 1};
        if (!tiles.empty()) view = {bounds.center(), (bounds.east - bounds.west) / 384};
        view.tilt = 70;
        request(view, {384, 384}, Activity::idle, true, cells, {}, tiles);
    }

    struct CachedResult {
        bool ready{};
        bool limited{};
        std::string status;
        bool skipped{};
        bool normalized{};
    };

    CachedResult cachedResult(ReliefTile id) {
        const std::lock_guard lock(mutex_);
        const auto& tile = *tiles_.at(id);
        const bool limited = tile.resourceBlock || std::ranges::any_of(enc_, [&](const auto& part) {
            return part->resourceBlock && appliesTo(*part, id);
        });
        auto result = tile.cachedResult;
        if (limited && result.ready) result = {false, true, "Relief preparation memory is unavailable"};
        result.limited |= limited;
        if (result.status.empty()) {
            result.status = limited ? "Relief preparation memory is unavailable" : "No usable relief inputs are cached";
        }
        return result;
    }

    std::optional<ReliefUpdate> take() {
        const std::lock_guard lock(mutex_);
        auto next = std::exchange(update_, std::nullopt);
        const bool usesLevelPreview = std::exchange(updateUsesLevelPreview_, false);
        if (next && shown_ && !viewportOnly_ && !usesLevelPreview) {
            // A published replacement is still pending until the renderer takes it.
            levelPreview_ = false;
            if (next->meshes.empty() && next->unmeshedDatumTiles.empty()) {
                presented_.reset();
            } else if (!presented_ || presented_->meshes != next->meshes ||
                       presented_->unmeshedDatumTiles != next->unmeshedDatumTiles) {
                std::set<EncReliefKey> sources;
                for (const auto& part : enc_) {
                    if (part->data) sources.insert(encReliefKey(part->cell, {}));
                }
                presented_ = PresentedLevel{next->meshes, next->unmeshedDatumTiles, next->datum,
                                             std::move(sources), lastRequest_->generation};
            } else {
                presented_->datum = next->datum;
            }
        }
        return next;
    }

    std::shared_ptr<const RegionalReliefCoverage> takeTerrainInputs() {
        const std::lock_guard lock(mutex_);
        if (cancelled_ || !terrainInputsDirty_) return {};
        auto coverage = std::make_shared<RegionalReliefCoverage>();
        coverage->reserve(tiles_.size());
        for (const auto& [id, tile] : tiles_) {
            RegionalReliefInputs entry{.tile = id, .rasters = {}, .frame = {}, .model = {},
                                       .charted = hasApplicableEnc(id)};
            for (std::size_t index = sources.size(); index > 0; --index) {
                for (const auto& raster : tile->parts[index - 1].rasters) {
                    entry.rasters.push_back({sources[index - 1], raster});
                }
            }
            if (entry.rasters.empty() && !entry.charted) continue;
            const auto& input = inputs(*tile);
            entry.frame = input.frame;
            entry.model = input.model;
            coverage->push_back(std::move(entry));
        }
        terrainInputsDirty_ = false;
        if ((terrainInputs_ && *terrainInputs_ == *coverage) || (!terrainInputs_ && coverage->empty())) return {};
        terrainInputs_ = std::move(coverage);
        return terrainInputs_;
    }

    void terrainPresentationChanged() {
        const std::lock_guard lock(mutex_);
        if (cancelled_ || !useTerrainHeightfield_) return;
        for (const auto id : preparingTiles_) {
            const auto found = tiles_.find(id);
            if (found != tiles_.end() && terrainState(*found->second, inputs(*found->second)) !=
                    RegionalTerrainState::unsupported) {
                found->second->prepareStop.request_stop();
            }
        }
        cancelQueuedPreparation(pendingWork(waiting_));
        publish();
        schedulePreparation();
        changed_.notify_all();
    }
    void wait() {
        {
            std::unique_lock lock(mutex_);
            changed_.wait(lock, [&] { return cancelled_ || (ready() && !stitching_ && !pendingStitch_); });
        }
        inventory_->wait();
    }

    void cancel() {
        const std::lock_guard lock(mutex_);
        if (cancelled_) return;
        cancelled_ = true;
        clearLevelPreview();
        stitchStop_.request_stop();
        pendingStitch_.reset();
        cancelQueuedWork();
        for (const auto& tile : ordered_) {
            stopDownloads(*tile);
            tile->prepareStop.request_stop();
        }
        for (const auto& cell : enc_) retireRelief(*cell);
        for (auto& worker : downloaders_) worker.request_stop();
        datumLoader_.request_stop();
        updateReservation();
        changed_.notify_all();
    }

private:
    enum class Phase { unchecked, checking, missing, loading, done };

    struct ViewRequest {
        View view;
        Point size;
        Activity charts;
        bool enabled;
        bool pressured;
        const EncReliefCell* cells;
        std::size_t count;
        std::optional<std::uint64_t> generation;

        bool operator==(const ViewRequest&) const = default;
    };

    struct PresentedLevel {
        decltype(ReliefUpdate::meshes) meshes;
        std::vector<ReliefTile> unmeshedDatumTiles;
        ReliefDatumSummary datum;
        std::set<EncReliefKey> sources;
        std::optional<std::uint64_t> sourceGeneration;
    };

    struct Part {
        Phase phase{Phase::unchecked};
        // Done without the raster, whose download failed: ask again after the retry delay.
        bool retry{};
        bool cachedNoCoverage{};
        // A same-level input with a verified vertical reference can cover
        // the default global request without another equivalent transfer.
        bool verifiedExact{};
        bool sourceTypesPending{};
        unsigned sourceTypeAttempts{};
        // When the raster was last asked for.
        std::chrono::steady_clock::time_point asked{};
        std::vector<ReliefRaster> rasters;
        std::stop_source stop;
    };

    // The tile's datum model for its current ENC sounding datum.
    struct DatumPart {
        Phase phase{Phase::unchecked};
        VerticalDatum frame;
        VerticalDatum physical;
        std::vector<VerticalDatum> authorities;
        // Done without VDatum, which failed: ask again after the retry delay.
        bool retry{};
        // When VDatum was last asked for this tile.
        std::chrono::steady_clock::time_point asked{};
        std::shared_ptr<const VerticalDatumModel> model;
        std::stop_source stop;
    };

    using MeshInput = ReliefMeshInputs;

    static std::size_t meshBytes(const ReliefMesh& mesh) {
        return mesh.vertices.capacity() * sizeof(ReliefVertex) + mesh.indices.capacity() * sizeof(std::uint32_t) +
            mesh.shorelines.capacity() * sizeof(ReliefVertex) + mesh.physical.capacity() * sizeof(float) +
            mesh.offshoreGrid.elevations.capacity() * sizeof(float) +
            mesh.provenance.capacity() * sizeof(ReliefProvenance) + mesh.boundaryPins.capacity() * sizeof(ReliefBoundaryPin);
    }

    static std::int64_t meshBytes(const std::shared_ptr<const ReliefMesh>& mesh) {
        return mesh ? static_cast<std::int64_t>(meshBytes(*mesh)) : 0;
    }

    struct ResourceBlock {
        explicit ResourceBlock(const ResourceSnapshot& snapshot, std::size_t meshPeak = 0)
            : temporary(snapshot.temporaryBytes), resident(snapshot.cpuBytes - snapshot.temporaryBytes),
              shared(snapshot.budget.sharedBytes ? snapshot.cpuBytes + snapshot.gpuBytes : 0),
              meshPeak(meshPeak) {}

        bool hasMoreHeadroomThan(const ResourceBlock& blocked, std::size_t sharedBudget) const {
            if (blocked.meshPeak) {
                // A mesh residency denial is unaffected by temporary-only releases,
                // unless they make room for the full job under a shared RAM budget.
                const auto available = [&](std::size_t used) { return sharedBudget - std::min(used, sharedBudget); };
                return resident < blocked.resident ||
                    (blocked.meshPeak > available(blocked.shared) && blocked.meshPeak <= available(shared));
            }
            return temporary < blocked.temporary || resident < blocked.resident || shared < blocked.shared;
        }

        std::size_t temporary, resident, shared, meshPeak;
    };

    struct Tile {
        Tile(ReliefTile tile, const ReliefProviderSelection& enabled) : id(tile) {
            for (std::size_t index = 0; index < parts.size(); ++index) {
                if (!enabled[index]) parts[index].phase = Phase::done;
            }
        }
        Tile(const Tile&) = delete;
        Tile& operator=(const Tile&) = delete;
        ~Tile() { relief_profile::adjust(relief_profile::Gauge::meshBytes, -meshBytes(mesh)); }
        ReliefTile id;
        bool visible{};
        double distance{}; // From the middle of the screen, while visible.
        std::array<Part, sources.size()> parts;
        DatumPart vdatum;
        mutable std::optional<MeshInput> input;
        MeshInput prepared;
        std::optional<MeshInput> rejected;
        std::shared_ptr<const ReliefMesh> mesh;
        bool fullSurface{};
        ReliefDatumSummary datum; // Of the prepared inputs, with or without a mesh.
        CachedResult cachedResult;
        bool fallbackMesh{};
        bool preparationFailed{};
        std::optional<ResourceBlock> resourceBlock;
        std::stop_source prepareStop;
    };

    struct EncPart {
        EncPart(EncReliefCell value, std::optional<ReliefTile> tile)
            : cell(std::move(value)), partition(tile), key(encReliefKey(cell, partition)) {}
        EncReliefCell cell;
        std::optional<ReliefTile> partition;
        EncReliefKey key;
        double distance{}; // From the middle of the screen.
        std::shared_ptr<const EncReliefData> data;
        std::stop_source stop;
        bool done{};
        bool preparationFailed{};
        std::optional<ReliefState> reported;
        std::optional<ResourceBlock> resourceBlock;
    };

    void observeRelief(EncPart& part, ReliefState state, std::string_view detail) {
        if (cacheOnly_ || !part.cell.generation || part.reported == state) return;
        inventory_->set(part.cell.generation, state, detail);
        part.reported = state;
    }

    void retireRelief(EncPart& part, bool invalidate = true) {
        part.stop.request_stop();
        if (invalidate) observeRelief(part, ReliefState::invalidated, "Viewport released this generation's relief");
    }

    void rememberResourceBlock(std::optional<ResourceBlock>& block, std::size_t meshPeak = 0) {
        const auto snapshot = resources_->snapshot();
        block.emplace(snapshot, meshPeak);
        checkedResourceRelease_ = std::min(checkedResourceRelease_.value_or(snapshot.releaseSequence),
                                           snapshot.releaseSequence);
    }

    bool retryBlockedResources(const ResourceSnapshot& snapshot) {
        // Optional relief can be refused before the global pressure threshold.
        // Retry when more memory is actually free. Another denied mesh may
        // have changed the release sequence by unwinding its own work buffers.
        if (!checkedResourceRelease_ || snapshot.releaseSequence <= *checkedResourceRelease_) return false;
        checkedResourceRelease_.reset();
        const ResourceBlock usage(snapshot);
        const auto unblocked = [&](std::optional<ResourceBlock>& block) {
            if (!block) return false;
            if (!usage.hasMoreHeadroomThan(*block, snapshot.budget.sharedBytes)) {
                checkedResourceRelease_ = snapshot.releaseSequence;
                return false;
            }
            block.reset();
            return true;
        };
        bool retry = false;
        for (const auto& cell : enc_) {
            if (!unblocked(cell->resourceBlock)) continue;
            cell->done = false;
            retry = true;
        }
        for (const auto& tile : ordered_) {
            if (!unblocked(tile->resourceBlock)) continue;
            tile->rejected.reset();
            retry |= tile->visible;
        }
        if (unblocked(stitchResourceBlock_)) {
            retryStitch_ = true;
            publish();
            retry = true;
        }
        return retry;
    }

    static void holdMesh(Tile& tile, std::shared_ptr<const ReliefMesh> mesh, bool fullSurface = false) {
        relief_profile::adjust(relief_profile::Gauge::meshBytes, meshBytes(mesh) - meshBytes(tile.mesh));
        tile.mesh = std::move(mesh);
        tile.fullSurface = fullSurface;
    }

    static void evictRetainedMesh(Tile& tile) {
        holdMesh(tile, {});
        tile.prepared = {};
        tile.input.reset();
        tile.datum = {};
    }

    bool reclaimOffscreenMesh() {
        // Nearby tiles follow the visible set in order of distance. Drop one
        // from the far end. A publication or stitch keeps its own reference
        // until it is safe to release the reservation.
        const auto victim = std::find_if(ordered_.rbegin(), ordered_.rend(), [](const auto& tile) {
            return !tile->visible && tile->mesh;
        });
        if (victim == ordered_.rend()) return false;
        evictRetainedMesh(**victim);
        resources_->recordEvictions(1);
        return true;
    }

    static void stopDownloads(Tile& tile) {
        for (auto& part : tile.parts) part.stop.request_stop();
        tile.vdatum.stop.request_stop();
    }

    static void stopTransfers(Tile& tile) {
        for (auto& part : tile.parts) {
            if (part.phase == Phase::loading) part.stop.request_stop();
        }
        if (tile.vdatum.phase == Phase::loading) tile.vdatum.stop.request_stop();
    }

    void prioritizeVisibleTransfers() const {
        // One worker handles each source. Local visible inputs come before
        // downloads, and both come before any pending prefetch.
        const auto prioritize = [&](auto part, auto eligible) {
            bool needsProbe = false, needsDownload = false;
            for (const auto& tile : ordered_) {
                if (!tile->visible || !mayProbe(*tile) || !eligible(*tile)) continue;
                const auto phase = part(*tile).phase;
                needsProbe |= phase == Phase::unchecked;
                needsDownload |= phase == Phase::missing && mayTransfer(*tile);
            }
            if (!needsProbe && !needsDownload) return;
            for (const auto& tile : ordered_) {
                auto& job = part(*tile);
                if ((job.phase == Phase::loading && (needsProbe || !tile->visible)) ||
                    (job.phase == Phase::checking && !tile->visible)) {
                    job.stop.request_stop();
                }
            }
        };
        for (std::size_t index = 0; index < sources.size(); ++index) {
            prioritize([index](Tile& tile) -> Part& { return tile.parts[index]; }, [](const Tile&) { return true; });
        }
        prioritize([](Tile& tile) -> DatumPart& { return tile.vdatum; },
                   [&](const Tile& tile) { return !awaitingEnc(tile); });
    }

    bool active(const Tile& tile) const {
        const auto current = tiles_.find(tile.id);
        return current != tiles_.end() && current->second.get() == &tile;
    }

    static Bounds tileWithHalo(ReliefTile id) {
        const auto tile = reliefTileBounds(id);
        const double halo = (tile.east - tile.west) / meshIntervals(id) * 2;
        return {tile.west - halo, tile.south - halo, tile.east + halo, tile.north + halo};
    }

    static bool intersects(Bounds cell, ReliefTile id) {
        const auto tile = tileWithHalo(id);
        const double shift = std::round((tile.center().x - cell.center().x) / worldWidth) * worldWidth;
        return tile.intersects({cell.west + shift, cell.south, cell.east + shift, cell.north});
    }

    // Selection uses one level of a wrapped quadtree. Two selected tiles
    // overlap only when one is an ancestor of the other.
    static bool overlaps(ReliefTile a, ReliefTile b) {
        if (a.zoom > b.zoom) std::swap(a, b);
        const auto shift = b.zoom - a.zoom;
        return a.x == (b.x >> shift) && a.y == (b.y >> shift);
    }

    void clearLevelPreview() {
        levelPreview_ = false;
        presented_.reset();
    }

    bool updateLevelPreview(std::span<const ReliefTile> visible, std::span<const EncReliefCell> cells,
                            std::optional<std::uint64_t> generation, bool shownChanged) {
        if (viewportOnly_ || cacheOnly_) return false;
        const bool holding = levelPreview_;
        if (!shown_ || shownChanged || visible.empty()) {
            clearLevelPreview();
            return holding;
        }
        if (!presented_) return false;
        const auto shownZoom = presented_->meshes.empty() ? presented_->unmeshedDatumTiles.front().zoom :
                                                          presented_->meshes.front().first.zoom;
        if (!holding && shownZoom == visible.front().zoom &&
            (visible_.empty() || shownZoom == visible_.front().zoom)) return false;
        const auto outsideView = [&](ReliefTile previous) {
            return std::ranges::none_of(visible, [&](ReliefTile tile) { return overlaps(tile, previous); });
        };
        std::erase_if(presented_->meshes, [&](const auto& entry) { return outsideView(entry.first); });
        std::erase_if(presented_->unmeshedDatumTiles, outsideView);
        if (presented_->meshes.empty() && presented_->unmeshedDatumTiles.empty()) {
            clearLevelPreview();
            return holding;
        }
        if (!presented_->sources.empty() && (!generation || presented_->sourceGeneration != generation)) {
            auto missing = presented_->sources;
            for (const auto& cell : cells) {
                missing.erase(encReliefKey(cell, {}));
                if (missing.empty()) break;
            }
            if (!missing.empty()) {
                clearLevelPreview();
                return holding;
            }
            presented_->sourceGeneration = generation;
        }
        levelPreview_ = true;
        return !holding;
    }

    static bool detailBefore(const EncPart* left, const EncPart* right) {
        const auto a = detailRank(left->cell);
        const auto b = detailRank(right->cell);
        return a != b ? a < b : left->key < right->key;
    }

    static bool appliesTo(const EncPart& source, ReliefTile tile) {
        return source.partition ? tile == *source.partition : intersects(source.cell.bounds, tile);
    }

    bool hasApplicableEnc(ReliefTile tile) const {
        return std::ranges::any_of(enc_, [&](const auto& cell) { return appliesTo(*cell, tile); });
    }

    const MeshInput& inputs(const Tile& tile) const {
        if (tile.input) return *tile.input;
        MeshInput result;
        std::vector<const EncPart*> detail;
        for (const auto& cell : enc_) {
            if (cell->data && appliesTo(*cell, tile.id)) detail.push_back(cell.get());
        }
        std::ranges::sort(detail, detailBefore);
        for (const auto* cell : detail) {
            result.enc.push_back({detailResolution(cell->cell), cell->data});
            const auto& rasters = cell->data->rasters;
            result.rasters.insert(result.rasters.end(), rasters.begin(), rasters.end());
        }
        result.frame = reliefFrame(result.enc);
        for (auto part = tile.parts.rbegin(); part != tile.parts.rend(); ++part) {
            result.rasters.insert(result.rasters.end(), part->rasters.begin(), part->rasters.end());
        }
        result.model = fixedModel_ ? fixedModel_ : tile.vdatum.model;
        if (!tile.vdatum.physical.id.empty()) result.frame = tile.vdatum.physical;
        return tile.input.emplace(std::move(result));
    }

    RegionalTerrainState terrainState(const Tile& tile, const MeshInput& input) const {
        if (!useTerrainHeightfield_ || !input.enc.empty() || input.rasters.empty() || hasApplicableEnc(tile.id)) {
            return RegionalTerrainState::unsupported;
        }
        return useTerrainHeightfield_(tile.id, input.rasters);
    }

    bool needsMesh(const Tile& tile, const MeshInput& input) const {
        return (!input.rasters.empty() || !input.enc.empty()) &&
               tile.prepared != input && (!tile.rejected || *tile.rejected != input) &&
               terrainState(tile, input) == RegionalTerrainState::unsupported;
    }

    bool awaitingEnc(const Tile& tile) const {
        return std::ranges::any_of(enc_, [&](const auto& cell) {
            return !cell->done && appliesTo(*cell, tile.id);
        });
    }

    bool canPrepareMesh(const Tile& tile) const {
        // Wait for the local ENC frame and cache probes. An outstanding
        // network transfer is a refinement and never gates a preview.
        if (awaitingEnc(tile)) return false;
        if (!viewportOnly_) {
            const auto probing = [](Phase phase) { return phase == Phase::unchecked || phase == Phase::checking; };
            if (probing(tile.vdatum.phase) ||
                std::ranges::any_of(tile.parts, [&](const auto& part) { return probing(part.phase); })) return false;
            return std::ranges::any_of(enc_, [&](const auto& cell) {
                return cell->data && appliesTo(*cell, tile.id);
            }) || std::ranges::any_of(tile.parts, [](const auto& part) { return !part.rasters.empty(); }) ||
                tile.vdatum.phase == Phase::done;
        }
        // Snapshots and offline preparation consume the final mesh.
        if (tile.vdatum.phase != Phase::done) return false;
        if (charts_ != Activity::idle) return false;
        return std::ranges::all_of(tile.parts, [](const auto& part) { return part.phase == Phase::done; });
    }

    // A raster already used by a preview remains valid when a new source
    // arrives or a finer crop of the same source replaces it. A replacement
    // at the same path may change both the data and its interpretation.
    bool compatiblePreview(const MeshInput& previous, const MeshInput& current) const {
        if (previous.frame != current.frame || (previous.model && !previous.sameFrame(current))) return false;
        if (previous.enc != current.enc) {
            if (viewportOnly_ || !previous.sameFrame(current)) return false;
            // A preview can stay visible while additional ENC layers refine it.
            // Every immutable layer already used must still be current and in order.
            auto candidate = current.enc.begin();
            for (const auto& layer : previous.enc) {
                candidate = std::find(candidate, current.enc.end(), layer);
                if (candidate == current.enc.end()) return false;
                ++candidate;
            }
        }
        return std::ranges::all_of(previous.rasters, [&](const ReliefRaster& raster) {
            return std::ranges::any_of(current.rasters, [&](const ReliefRaster& candidate) {
                if (raster.kind != candidate.kind || raster.source != candidate.source ||
                    raster.landOnly != candidate.landOnly || raster.datum != candidate.datum) return false;
                if (raster.path != candidate.path) return true;
                // Adding optional quality metadata refines the same source
                // and can keep its previous preview visible during preparation.
                return raster.identity == candidate.identity && raster.footprint == candidate.footprint &&
                    raster.coverage == candidate.coverage && raster.nativePreview == candidate.nativePreview;
            });
        });
    }

    bool compatiblePreview(const Tile& tile, const MeshInput& current) const {
        return tile.fallbackMesh ? tile.prepared == current : compatiblePreview(tile.prepared, current);
    }

    bool ready() const {
        return std::ranges::all_of(enc_, [](const auto& cell) { return cell->done; }) &&
               std::ranges::all_of(visible_, [&](ReliefTile id) {
            const auto& tile = *tiles_.at(id);
            const auto& input = inputs(tile);
            return std::ranges::all_of(tile.parts, [](const auto& part) { return part.phase == Phase::done; }) &&
                   tile.vdatum.phase == Phase::done && !needsMesh(tile, input);
        });
    }

    void reportViewportRelief(const ReliefUpdate& update) {
        struct CoverageStatus {
            EncPart* source{};
            bool pending{}, usable{}, omitted{}, missing{}, failed{}, limited{};
        };
        std::map<const DatasetGeneration*, CoverageStatus> generations;
        for (const auto& part : enc_) {
            if (!part->cell.generation) continue;
            auto& status = generations[part->cell.generation.get()];
            if (!status.source) status.source = part.get();
            status.pending |= !part->done;
            status.limited |= part->resourceBlock.has_value();
            status.failed |= part->preparationFailed;
            if (!part->done || part->resourceBlock) continue;
            if (!part->data) {
                status.missing = true;
                continue;
            }

            for (const auto id : visible_) {
                if (!appliesTo(*part, id)) continue;
                const auto& tile = *tiles_.at(id);
                const bool usesGeneration = std::ranges::any_of(tile.prepared.enc, [&](const auto& layer) {
                    return layer.data == part->data;
                });
                status.usable |= usesGeneration && std::ranges::any_of(update.meshes, [&](const auto& rendered) {
                    return rendered.first == id;
                });
                status.omitted |= usesGeneration && tile.datum.omitted != 0;
                status.failed |= usesGeneration && tile.preparationFailed;
                status.missing |= tile.parts[sourceIndex(Source::etopo)].rasters.empty() &&
                                  tile.parts[sourceIndex(Source::gebco)].rasters.empty();
                if (tile.resourceBlock) {
                    status.limited |= std::ranges::any_of(inputs(tile).enc, [&](const auto& layer) {
                        return layer.data == part->data;
                    });
                }
            }
        }
        for (auto& [generation, status] : generations) {
            auto& part = *status.source;
            if (status.limited) {
                observeRelief(part, status.usable ? ReliefState::partial : ReliefState::pending,
                              "Visible relief is waiting for preparation memory");
            } else if (status.pending || !update.ready) {
                observeRelief(part, status.usable ? ReliefState::partial : ReliefState::pending,
                              status.usable ? "Visible relief is refining its inputs" : "Viewport relief requested");
            } else if (status.failed) {
                observeRelief(part, ReliefState::failed, "Viewport relief preparation failed");
            } else if (status.omitted) {
                observeRelief(part, ReliefState::unsupportedDatum, "Some elevations lack a conversion to the relief datum");
            } else if (status.missing || !status.usable) {
                observeRelief(part, ReliefState::missingSources,
                              status.usable ? "ENC relief is available with missing inputs"
                                            : "No usable relief mesh was prepared for this generation");
            } else {
                observeRelief(part, ReliefState::prepared, "Viewport relief inputs are ready");
            }
        }
    }

    void publish() {
        if (cacheOnly_) return;
        ReliefUpdate next;
        next.visible = visible_;
        next.ready = ready();
        std::set<std::string> frames, unavailable;
        for (const auto id : visible_) {
            auto& tile = *tiles_.at(id);
            const auto& input = inputs(tile);
            if (tile.cachedResult.normalized && tile.prepared == input) ++next.normalized;
            next.resourceLimited += tile.resourceBlock || std::ranges::any_of(enc_, [&](const auto& part) {
                return part->resourceBlock && intersects(part->cell.bounds, id);
            });
            if (terrainState(tile, input) == RegionalTerrainState::presented || !compatiblePreview(tile, input)) {
                if (tile.mesh) {
                    holdMesh(tile, {});
                    tile.prepared = {};
                    tile.datum = {};
                }
                continue;
            }
            if (tile.mesh) next.meshes.emplace_back(id, tile.mesh);
            if ((!tile.mesh || tile.mesh->indices.empty()) && tile.datum.omitted && !tile.prepared.enc.empty()) {
                next.unmeshedDatumTiles.push_back(id);
            }
            frames.insert(tile.datum.frames.begin(), tile.datum.frames.end());
            unavailable.insert(tile.datum.unavailable.begin(), tile.datum.unavailable.end());
            next.datum.omitted += tile.datum.omitted;
            next.datum.continued += tile.datum.continued;
        }
        next.datum.frames.assign(frames.begin(), frames.end());
        next.datum.unavailable.assign(unavailable.begin(), unavailable.end());
        if (next.datum.unavailable.size() > 4) next.datum.unavailable.resize(4);

        if (next.meshes == stitchedBases_ && !retryStitch_) {
            if (pendingStitch_) invalidateStitch();
            finishUpdate(std::move(next), stitched_);
            return;
        }
        retryStitch_ = false;
        if (next.meshes.size() < 2) {
            invalidateStitch();
            stitched_ = {};
            stitchResourceBlock_.reset();
            stitchedBases_ = next.meshes;
            finishUpdate(std::move(next), stitched_);
            return;
        }
        if (!pendingStitch_ || next.meshes != pendingStitch_->meshes) invalidateStitch();
        pendingStitch_ = next;
        scheduleStitch();

        // Keep a stitched group only while its visible members can all draw
        // their previous variants. A single member reverting to its base can
        // reopen an edge for a neighbor whose own base did not change.
        std::vector<bool> reuse(stitchedBases_.size());
        for (std::size_t i = 0; i < stitchedBases_.size(); ++i) {
            reuse[i] = std::ranges::find(next.meshes, stitchedBases_[i]) != next.meshes.end();
        }
        if (!stitched_.tiles.empty()) {
            bool changed;
            do {
                changed = false;
                for (std::size_t i = 0; i < reuse.size(); ++i) {
                    if (!reuse[i]) continue;
                    const auto current = [&](const auto& weak) {
                        const auto mesh = weak.lock();
                        const auto previous = std::ranges::find_if(stitchedBases_, [&](const auto& base) {
                            return base.second == mesh;
                        });
                        if (previous == stitchedBases_.end()) return false;
                        if (!viewportOnly_ && !std::ranges::binary_search(visible_, previous->first)) return true;
                        return static_cast<bool>(reuse[static_cast<std::size_t>(previous - stitchedBases_.begin())]);
                    };
                    if (!std::ranges::all_of(stitched_.tiles[i].neighbors, current)) {
                        reuse[i] = false;
                        changed = true;
                    }
                }
            } while (changed);
        }

        // Interactive views can draw local meshes while new seams are prepared.
        for (auto& entry : next.meshes) {
            const auto found = std::ranges::find(stitchedBases_, entry);
            if (found != stitchedBases_.end() && reuse[static_cast<std::size_t>(found - stitchedBases_.begin())]) {
                if (!stitched_.tiles.empty()) {
                    entry.second = stitched_.tiles[static_cast<std::size_t>(found - stitchedBases_.begin())].mesh;
                }
            } else if (viewportOnly_) {
                entry.second.reset();
            }
        }
        if (viewportOnly_) std::erase_if(next.meshes, [](const auto& entry) { return !entry.second; });
        next.ready = false;
        emitUpdate(std::move(next));
    }

    void invalidateStitch() {
        ++stitchGeneration_;
        stitchStop_.request_stop();
        pendingStitch_.reset();
    }

    void scheduleStitch() {
        if (stitching_ || !pendingStitch_ || !mayPrepare()) return;
        stitchJob_ = preparation_.tryPostTracked(reliefPriority(), [this] { prepareStitch(); });
        stitching_ = stitchJob_.has_value();
        if (!stitching_) deferQueueAdmission();
    }

    void prepareStitch() {
        std::unique_lock lock(mutex_);
        stitchJob_.reset();
        if (mayPrepare() && pendingStitch_) {
            const auto generation = stitchGeneration_;
            stitchStop_ = std::stop_source{};
            const auto stop = stitchStop_.get_token();
            const auto bases = pendingStitch_->meshes;
            const auto previous = stitched_.tiles;
            lock.unlock();
            std::vector<std::shared_ptr<const ReliefMesh>> meshes;
            meshes.reserve(bases.size());
            for (const auto& entry : bases) meshes.push_back(entry.second);
            ReliefStitchResult result;
            try {
                result = stitchReliefMeshes(meshes, previous, resources_, stop);
            } catch (const std::exception& failure) {
                // Publish the meshes unstitched rather than retry the same failure.
                std::osyncstream(std::cerr) << "Relief stitch failed: " << failure.what() << '\n';
            }
            lock.lock();
            if (!cancelled_ && generation == stitchGeneration_ && pendingStitch_ && !stop.stop_requested()) {
                if (std::ranges::any_of(result.issues, [](const auto& edge) {
                    return edge.status == ReliefBoundaryStatus::resourceLimited;
                })) rememberResourceBlock(stitchResourceBlock_);
                else stitchResourceBlock_.reset();
                stitched_ = std::move(result);
                stitchedBases_ = bases;
                finishUpdate(std::move(*pendingStitch_), stitched_);
                pendingStitch_.reset();
            }
        }
        stitching_ = false;
        scheduleStitch();
        changed_.notify_all();
    }

    void finishUpdate(ReliefUpdate next, const ReliefStitchResult& seams) {
        for (std::size_t i = 0; i < seams.tiles.size(); ++i) next.meshes[i].second = seams.tiles[i].mesh;
        next.datum.boundaries = seams.issues;
        next.datum.mixedFrameEdges = std::ranges::count_if(seams.issues, [](const auto& edge) {
            return edge.status == ReliefBoundaryStatus::unrelatedDatums;
        });
        if (stitchResourceBlock_) ++next.resourceLimited;
        emitUpdate(std::move(next));
    }

    void emitUpdate(ReliefUpdate next) {
        const bool notify = !update_;
        reportViewportRelief(next);
        updateUsesLevelPreview_ = false;
        // Resource-denied preparation may be settled without a replacement surface.
        if (levelPreview_ && (!next.ready || next.resourceLimited)) {
            const bool replacementCoversPreview = std::ranges::all_of(next.visible, [&](ReliefTile tile) {
                const auto& current = *tiles_.at(tile);
                if (terrainState(current, inputs(current)) == RegionalTerrainState::presented) return true;
                const auto replacement = std::ranges::find(next.meshes, tile, [](const auto& entry) {
                    return entry.first;
                });
                const bool fullSurface = replacement != next.meshes.end() && current.fullSurface;
                const bool protectsFill = std::ranges::find(next.unmeshedDatumTiles, tile) != next.unmeshedDatumTiles.end();
                if (!fullSurface && !protectsFill && std::ranges::any_of(presented_->unmeshedDatumTiles,
                        [&](ReliefTile previous) { return overlaps(tile, previous); })) return false;
                // Shorelines and partial raster coverage can arrive before a full surface.
                return std::ranges::all_of(presented_->meshes, [&](const auto& entry) {
                    return !overlaps(tile, entry.first) || (replacement != next.meshes.end() &&
                        (entry.second->indices.empty() || replacement->second == entry.second ||
                         fullSurface));
                });
            });
            if (!replacementCoversPreview) {
                // Present a single level during the handoff. Mixing an old
                // parent with its new children produces overlapping surfaces.
                next.meshes = presented_->meshes;
                next.unmeshedDatumTiles = presented_->unmeshedDatumTiles;
                next.datum = presented_->datum;
                updateUsesLevelPreview_ = true;
            }
        }
        update_ = std::move(next);
        if (notify && wake_) wake_();
    }

    static ReliefDatumSummary summarize(const ReliefMesh& mesh) {
        ReliefDatumSummary summary;
        if (!mesh.frame.empty()) summary.frames.push_back(VerticalDatum{mesh.frame}.name());
        bool omitted = false, continued = false;
        for (const auto& record : mesh.provenance) {
            if (record.status == DatumStatus::partial || record.status == DatumStatus::unavailable) {
                // A source no vertex needed did not degrade the mesh.
                if (record.omitted > 0 || record.status == DatumStatus::unavailable) {
                    omitted = true;
                    if (std::ranges::find(summary.unavailable, record.source) == summary.unavailable.end()) {
                        summary.unavailable.push_back(record.source);
                    }
                }
            }
            continued |= record.continued;
        }
        summary.omitted = omitted;
        summary.continued = continued;
        return summary;
    }

    // Local visible relief can refine while charts load. Relief transfers
    // yield their network slots while charts of equal or greater urgency load.
    bool mayTransfer(const Tile& tile) const {
        return transferMayRun(tile.visible ? Activity::visible : Activity::background, charts_);
    }

    bool mayProbe(const Tile& tile) const {
        return (tile.visible && shown_) || mayTransfer(tile);
    }

    // Hidden relief is speculative. Keep its progress, but release workers
    // and stop I/O while any chart work in the new view is outstanding.
    bool mayPrepare() const {
        return !cancelled_ && (shown_ || charts_ != Activity::visible);
    }

    Priority reliefPriority() const { return shown_ ? Priority::shownRelief : Priority::visibleRelief; }

    void cancelQueuedPreparation(std::size_t keep) {
        for (auto& job : preparationJobs_) {
            if (waiting_ <= keep) break;
            if (!job || !preparation_.cancelQueued(*job)) continue;
            job.reset();
            --preparing_;
            --waiting_;
        }
    }

    void cancelQueuedWork() {
        admissionRetry_.reset();
        cancelQueuedPreparation(0);
        if (stitchJob_ && preparation_.cancelQueued(*stitchJob_)) {
            stitchJob_.reset();
            stitching_ = false;
        }
    }

    void deferQueueAdmission() {
        if (admissionRetry_) return;
        admissionRetry_ = std::chrono::steady_clock::now() + std::chrono::milliseconds(25);
        changed_.notify_all();
    }

    void terrainInputsChanged() {
        if (!publishTerrainInputs_ || terrainInputsDirty_) return;
        terrainInputsDirty_ = true;
        if (wake_) wake_();
    }

    // Reserve capacity against lower-priority work while visible relief
    // has CPU jobs. Remote dependencies alone do not hold a worker slot.
    void updateReservation() {
        const bool reserve = !viewportOnly_ && shown_ && !cancelled_ && preparing_ > 0;
        if (reserve == reserving_) return;
        reserving_ = reserve;
        preparation_.reserve(Priority::shownRelief, reserve ? 1 : 0);
    }

    // Tiles left without a raster ask again once `retrying`. The tile asked
    // longest ago goes first, so one that keeps failing does not hold back
    // the others.
    std::shared_ptr<Tile> nextPart(std::size_t source, bool retrying) const {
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
                    return isMarinePreview(raster.nativePreview);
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
        for (const bool visible : {true, false}) {
            std::shared_ptr<Tile> next;
            for (const auto& tile : ordered_) {
                if (tile->visible != visible || !mayProbe(*tile) || !eligible(*tile)) continue;
                const auto& part = partOf(*tile);
                if (part.phase == Phase::unchecked) return tile;
                if (mayTransfer(*tile) &&
                    (part.phase == Phase::missing || (retrying && part.phase == Phase::done && part.retry)) &&
                    (!next || part.asked < partOf(*next).asked)) {
                    next = tile;
                }
            }
            if (next) return next;
        }
        return {};
    }

    void load(std::size_t index, std::stop_token shutdown) {
        using Clock = std::chrono::steady_clock;
        const Source source = sources[index];
        const auto& provider = reliefProviderInfo(source);
        const bool cop = source == Source::copernicus30 || source == Source::copernicus90;
        auto copernicus = cop ? std::make_unique<CopernicusRelief>() : nullptr;
        RawGridChecks checks(true);
        std::unique_lock lock(mutex_);
        std::shared_ptr<Tile> tile;
        bool warned = false;
        unsigned failedTransfers{};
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
            const bool picked = wakeAt != Clock::time_point::max() ? changed_.wait_until(lock, shutdown, wakeAt, pick)
                                                                    : changed_.wait(lock, shutdown, pick);
            if (shutdown.stop_requested()) return;
            if (!picked) continue;
            auto& part = tile->parts[index];
            const bool checking = part.phase == Phase::unchecked;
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
                const auto raster = std::ranges::find(part.rasters, path, &ReliefRaster::path);
                const auto identity = raster == part.rasters.end() ? std::string{} : raster->identity;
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
                    const auto prior = std::ranges::find(part.rasters, path, &ReliefRaster::path);
                    if (prior != part.rasters.end() && prior->gebcoTypes != types) {
                        prior->gebcoTypes = std::move(types);
                        tile->input.reset();
                        terrainInputsChanged();
                    }
                }
                if (tile->visible && ready()) publish();
                schedulePreparation();
                changed_.notify_all();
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
            try {
                if (checking) {
                    raster = cachedRaw(cache_, source, id, checks, token);
                    if (!raster.hasElevation() && requested != id) {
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
                    if (!exact && onScreen) {
                        auto parent = requested;
                        while (parent.zoom > 1 && !raster.hasElevation() && !token.stop_requested()) {
                            parent = {parent.zoom - 1, parent.x / 2, parent.y / 2};
                            raster = cachedRaw(cache_, source, parent, checks, token);
                        }
                    }
                } else if (fetching) {
                    std::optional<ResourceReservation> buffer;
                    if (resources_) buffer = resources_->tryReserve(ResourceKind::download, transferMemory(source),
                                                                    Priority::visibleRelief);
                    if (!resources_ || buffer) {
                        raster = fetchRaw(cache_, source, requested, download_, checks, copernicus.get(), enabledSources_, token);
                        cachedNoCoverage = raster && !raster.hasElevation();
                    }
                    else {
                        failed = true;
                        retryAfter = Clock::now() + rasterRetry_;
                    }
                } else {
                    // A download failed moments ago: go ahead without the raster for now.
                    failed = available;
                }
                const auto add = [&](RawRaster raw) {
                    if (!raw.hasElevation() || token.stop_requested()) return;
                    auto identity = (raw.path.extension() == ".tif" ? relief_detail::rawTiffIdentity(raw.grid.info) :
                        relief_detail::fileIdentity(raw.grid.info)) + raw.grid.sidecars;
                    VerticalDatum datum;
                    if (source == Source::etopo) {
                        datum = raw.grid.metadata.datum == GridDatum::egm2008 ? VerticalDatum::egm2008() :
                            VerticalDatum::unknown("ETOPO without EGM2008 metadata");
                    } else if (source == Source::usgs) {
                        datum = VerticalDatum::unknown("3DEP vertical datum not verified");
                        const auto recorded = fetching ? fetchUsgsDatums(raw.path, requested, downloadReliefMetadata, token) :
                                                        cachedUsgsDatum(raw.path);
                        if (recorded) datum = *recorded;
                        else if (fetching) {
                            failed = true;
                            backoff();
                        } else unverified = exact;
                    }
                    if (cop) datum = VerticalDatum::egm2008();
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
                            case GridDatum::unknown: return;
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
                    rasters.push_back({std::move(raw.path), provider.landOnly,
                                       provider.landOnly ? ReliefRasterKind::landDem : ReliefRasterKind::regional,
                                       std::move(datum), name, std::move(identity), {}, raw.grid.metadata.coverage,
                                       preview, std::move(types)});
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
                continue;
            }
            if ((cachedNoCoverage || (checking && offline_)) && !cacheOnly_ &&
                !onScreen && tile->visible && rasters.empty()) {
                // The offscreen probe did not search for ancestors or children.
                part.phase = Phase::unchecked;
                continue;
            }
            if (!rasters.empty() && part.rasters != rasters) {
                part.rasters = std::move(rasters);
                tile->input.reset();
                terrainInputsChanged();
            }
            const bool missing = available && !offline_ && checking && (!exactChecked || unverified);
            part.phase = missing ? Phase::missing : Phase::done;
            part.retry = failed && !missing;
            part.cachedNoCoverage = cachedNoCoverage;
            if (optionalTypes && !missing) {
                const auto exactPath = rawPath(cache_, source, requested, ".nc");
                const auto matching = std::ranges::find(part.rasters, exactPath, &ReliefRaster::path);
                part.sourceTypesPending = matching != part.rasters.end() &&
                    !matching->gebcoTypes && part.sourceTypeAttempts < 2;
            }
            if (checking) part.verifiedExact = etopoVerified;
            skipDuplicateGlobal(*tile);
            if (tile->visible && ready()) publish();
            schedulePreparation();
            changed_.notify_all();
        }
    }

    std::shared_ptr<Tile> nextMesh() const {
        for (const auto& tile : ordered_) {
            if (!tile->visible || preparingTiles_.contains(tile->id) || !canPrepareMesh(*tile)) continue;
            if (needsMesh(*tile, inputs(*tile))) return tile;
        }
        return {};
    }

    VerticalDatum datumFrame(const Tile& tile) const {
        const EncPart* known = nullptr;
        const EncPart* fallback = nullptr;
        for (const auto& cell : enc_) {
            if (!cell->data || cell->data->datums.soundings.empty() || !appliesTo(*cell, tile.id)) continue;
            if (!fallback || detailBefore(cell.get(), fallback)) fallback = cell.get();
            if (cell->data->datums.soundings.front().known() && (!known || detailBefore(cell.get(), known))) {
                known = cell.get();
            }
        }
        if (known) return known->data->datums.soundings.front();
        if (fallback) return fallback->data->datums.soundings.front();
        return VerticalDatum::egm2008();
    }

    std::vector<VerticalDatum> datumAuthorities(const Tile& tile, const VerticalDatum& frame) const {
        std::vector<VerticalDatum> authorities{frame};
        for (const auto& cell : enc_) {
            if (!cell->data || !appliesTo(*cell, tile.id)) continue;
            for (const auto& datum : cell->data->datums.soundings) {
                if (datum.known() && datum != frame) authorities.push_back(datum);
            }
        }
        std::ranges::sort(authorities);
        authorities.erase(std::ranges::unique(authorities).begin(), authorities.end());
        return authorities;
    }

    VdatumLattice datumLattice(const Tile& tile, const VerticalDatum& frame) const {
        // The relief display ramp needs a wider raster halo. Datum caches
        // cover the existing two-knot physical and chart-normal stencil.
        const auto box = geographic(requestBounds(tile.id, 2));
        return vdatumLattice(tile.id.zoom, box.west, box.south, box.east, box.north, frame);
    }

    void recheckDatum(Tile& tile) const {
        auto& part = tile.vdatum;
        if (part.phase == Phase::unchecked) return;
        const auto frame = datumFrame(tile);
        if (part.frame == frame && part.authorities == datumAuthorities(tile, frame)) return;
        part.stop.request_stop();
        part.model.reset();
        part.physical = {};
        part.phase = Phase::unchecked;
        tile.input.reset();
    }

    // Datums of the visible tiles and their neighbours at the same zoom.
    // Coarser prefetch tiles ask VDatum only once they are shown. Tiles left
    // without VDatum ask again once `retrying`. The tile asked longest ago
    // goes first, so one that keeps failing does not hold back the others.
    std::shared_ptr<Tile> nextDatum(bool retrying) const {
        const int zoom = visible_.empty() ? -1 : visible_.front().zoom;
        return nextTransfer(retrying, [](const Tile& tile) -> const DatumPart& { return tile.vdatum; },
                            [&](const Tile& tile) { return tile.id.zoom == zoom && !awaitingEnc(tile); });
    }

    void loadDatums(std::stop_token shutdown) {
        using Clock = std::chrono::steady_clock;
        std::unique_lock lock(mutex_);
        std::shared_ptr<Tile> tile;
        bool warned = false;
        Clock::time_point retryAfter{};
        for (;;) {
            if (shutdown.stop_requested()) return;
            if (admissionRetry_ && Clock::now() >= *admissionRetry_) {
                admissionRetry_.reset();
                scheduleStitch();
                schedulePreparation();
            }
            // Other scheduler clients can free queue slots without notifying
            // this loader. Retry rejected admissions even while the view is idle.
            const auto admission = admissionRetry_;
            auto wakeAt = admission;
            if (Clock::now() < retryAfter && (!wakeAt || retryAfter < *wakeAt)) wakeAt = retryAfter;
            const auto pick = [&] {
                tile = nextDatum(Clock::now() >= retryAfter);
                return tile || admissionRetry_ != admission;
            };
            if (wakeAt) changed_.wait_until(lock, shutdown, *wakeAt, pick);
            else changed_.wait(lock, shutdown, pick);
            if (shutdown.stop_requested()) return;
            if (!tile) continue;
            auto& part = tile->vdatum;
            const bool checking = part.phase == Phase::unchecked;
            part.phase = checking ? Phase::checking : Phase::loading;
            part.stop = std::stop_source{};
            const auto token = part.stop.get_token();
            const std::stop_callback cancelJob(shutdown, [source = part.stop]() mutable { source.request_stop(); });
            const auto lattice = datumLattice(*tile, datumFrame(*tile));
            part.frame = lattice.frame;
            part.authorities = datumAuthorities(*tile, part.frame);
            const auto authorities = part.authorities;
            const auto box = geographic(tileWithHalo(tile->id));
            lock.unlock();
            const auto coverage = localModel_ ? localModel_->subset(box.west, box.south, box.east, box.north)
                                              : VerticalDatumModel{};
            const bool localComplete =
                coverage.covers(VerticalDatum::navd88(), lattice.frame, box.west, box.south, box.east, box.north) &&
                coverage.covers(VerticalDatum::egm2008(), lattice.frame, box.west, box.south, box.east, box.north);
            const bool available = !fixedModel_ && !localComplete && VdatumSeparations::covers(lattice);
            const bool fetching = available && !offline_ && !checking && Clock::now() >= retryAfter;
            std::optional<VerticalDatumModel> model;
            bool complete = !available;
            bool failed = false;
            try {
                if (available && checking) {
                    model = separations_.stored(lattice);
                    complete = model.has_value();
                    if (!complete) model = separations_.partial(lattice);
                } else if (fetching) {
                    model = separations_.fetch(lattice, token);
                    complete = true;
                } else {
                    // VDatum failed moments ago: go ahead without it for now.
                    failed = available;
                }
            } catch (const std::exception& error) {
                if (!token.stop_requested()) {
                    failed = true;
                    retryAfter = Clock::now() + vdatumRetry_;
                    if (!warned) {
                        std::cerr << "Relief datum: " << error.what() << '\n';
                        warned = true;
                    }
                }
            }
            auto merged = model ? coverage.withFallback(*model) : coverage;
            const auto& physicalModel = fixedModel_ ? *fixedModel_ : merged;
            const auto common = physicalModel.commonFrame(authorities, {box.west, box.south, box.east, box.north});
            lock.lock();
            if (shutdown.stop_requested()) return;
            if (!active(*tile) || part.phase == Phase::unchecked) continue;
            if (token.stop_requested()) {
                part.phase = checking ? Phase::unchecked : Phase::missing;
                continue;
            }
            if (fetching) part.asked = Clock::now();
            if (checking || model || !available) {
                part.model = merged.identity() == "none" ? nullptr
                    : std::make_shared<const VerticalDatumModel>(std::move(merged));
                part.physical = common.value_or(part.frame);
                tile->input.reset();
                terrainInputsChanged();
            }
            const bool missing = available && !offline_ && checking && !complete;
            part.phase = missing ? Phase::missing : Phase::done;
            part.retry = !offline_ && failed && !missing;
            recheckDatum(*tile);
            if (tile->visible && ready()) publish();
            schedulePreparation();
            changed_.notify_all();
        }
    }

    std::shared_ptr<EncPart> nextEnc() const {
        // These sources are already on disk. Their visible relief work can
        // run while the ENC downloader warms areas outside the current view.
        const auto found = std::ranges::find_if(enc_, [&](const auto& cell) {
            return !cell->done && !preparingCells_.contains(cell->key);
        });
        return found != enc_.end() ? *found : nullptr;
    }

    // Unclaimed tile meshes and ENC cells, counting no further than limit.
    std::size_t pendingWork(std::size_t limit) const {
        std::size_t count = 0;
        for (const auto& cell : enc_) {
            if (count == limit) return count;
            if (!cell->done && !preparingCells_.contains(cell->key)) ++count;
        }
        for (const auto& tile : ordered_) {
            if (count == limit) return count;
            if (tile->visible && !preparingTiles_.contains(tile->id) && canPrepareMesh(*tile) &&
                needsMesh(*tile, inputs(*tile))) {
                ++count;
            }
        }
        return count;
    }

    // The coordinator, download workers and finishing jobs call this with
    // mutex_ held. No preparation worker waits for a download or another job.
    // A posted job picks its work only when it starts, so work nearer the
    // middle of the screen that becomes due meanwhile still goes first.
    void schedulePreparation() {
        if (mayPrepare() && preparing_ < preparation_.size()) {
            const auto wanted = waiting_ + preparation_.size() - preparing_;
            const auto jobs = pendingWork(wanted);
            for (std::size_t slot = 0; waiting_ < jobs && slot < preparationJobs_.size(); ++slot) {
                if (preparationJobs_[slot]) continue;
                const auto job = preparation_.tryPostTracked(reliefPriority(), [this, slot] { prepareNext(slot); });
                if (!job) {
                    deferQueueAdmission();
                    break;
                }
                preparationJobs_[slot] = job;
                ++preparing_;
                ++waiting_;
            }
        }
        updateReservation();
    }

    // A tile mesh goes before an ENC cell equally near the middle of the
    // screen, so terrain appears before the chart refines it.
    void prepareNext(std::size_t slot) {
        std::unique_lock lock(mutex_);
        preparationJobs_[slot].reset();
        --waiting_;
        auto tile = mayPrepare() ? nextMesh() : nullptr;
        auto cell = mayPrepare() ? nextEnc() : nullptr;
        if (tile && (!cell || tile->distance <= cell->distance)) {
            tile->prepareStop = std::stop_source{};
            preparingTiles_.insert(tile->id);
            lock.unlock();
            prepareMesh(*tile);
        } else if (cell) {
            cell->stop = std::stop_source{};
            preparingCells_.insert(cell->key);
            lock.unlock();
            prepareEnc(cell);
        } else {
            preparationFinished();
        }
    }

    void preparationFinished() {
        --preparing_;
        changed_.notify_all();
        schedulePreparation();
    }

    void prepareEnc(const std::shared_ptr<EncPart>& cell) {
        const auto token = cell->stop.get_token();
        std::optional<EncReliefData> data;
        bool failed = false;
        bool limited = false;
        try {
            if (!token.stop_requested()) {
                if (cell->partition) {
                    data = prepareEncRelief(cache_, cell->cell.name, cell->cell.generation,
                        tileWithHalo(*cell->partition), token, resources_);
                } else {
                    const auto& source = cell->cell.source;
                    data = source.path.empty() ? prepareEncRelief(cache_, cell->cell.name, token, resources_)
                                               : prepareEncRelief(cache_, cell->cell.name, source, token, resources_);
                }
            }
        } catch (const ResourcePressure&) {
            limited = true;
            data.reset();
        } catch (const std::exception& error) {
            failed = true;
            if (!token.stop_requested()) std::cerr << "ENC relief " << cell->cell.name << ": " << error.what() << '\n';
        }
        const std::lock_guard lock(mutex_);
        if (!cancelled_ && !token.stop_requested() && std::ranges::find(enc_, cell) != enc_.end()) {
            cell->preparationFailed = failed;
            if (limited) rememberResourceBlock(cell->resourceBlock);
            if (data) {
                cell->data = std::make_shared<const EncReliefData>(std::move(*data));
                for (const auto& tile : ordered_) {
                    if (appliesTo(*cell, tile->id)) {
                        tile->input.reset();
                        recheckDatum(*tile);
                    }
                }
                terrainInputsChanged();
            }
            cell->done = true;
            prioritizeVisibleTransfers();
            if (limited || !cell->data || ready()) publish();
        }
        preparingCells_.erase(cell->key);
        preparationFinished();
    }

    static ReliefMesh buildMesh(ReliefTile tile, const MeshInput& input, ResourceReservation& work,
                                std::stop_token stop, bool allowOffshoreDecimation) {
        // Every cell's sounding datums, in one table for the tile's observations.
        std::vector<ReliefObservationSource> observationSources;
        const auto limit = tileWithHalo(tile);
        const auto centerX = limit.center().x;
        const auto rebase = [centerX](Point point) {
            point.x = centerX + std::remainder(point.x - centerX, worldWidth);
            return point;
        };
        std::vector<ReliefControl> controls;
        std::vector<ReliefContourSegment> shorelines;
        std::vector<ChartCoverage> coverage;
        std::vector<ReliefSurfaceMask> surfaceMasks;
        std::vector<ReliefProvenance> datumIssues;
        std::vector<std::vector<unsigned char>> unavailableWkb;
        std::vector<ReliefSurfaceMask> datumMasks;
        unavailableWkb.reserve(input.enc.size());
        datumMasks.reserve(input.enc.size());
        std::size_t finerCount = 0;
        std::size_t resolutionGroup = 0;
        std::optional<relief_profile::Scope> timer(std::in_place, relief_profile::Stage::meshSelect);
        for (std::size_t cell = 0; cell < input.enc.size(); ++cell) {
            if (stop.stop_requested()) return {};
            const auto& [resolution, prepared] = input.enc[cell];
            const auto& data = prepared->observations();
            const auto firstDatum = observationSources.size();
            const auto& datums = prepared->datums.soundings;
            for (const auto& datum : datums) {
                observationSources.push_back({datum, prepared->name + " " + prepared->datums.edition +
                                                     (datums.size() > 1 ? " (" + datum.name() + ")" : "")});
            }
            if (cell != 0 && resolution != input.enc[cell - 1].resolution) {
                finerCount = coverage.size();
                ++resolutionGroup;
            }
            const auto finer = std::span(coverage).first(finerCount);
            const auto& unavailable = unavailableWkb.emplace_back(unsupportedWater(*prepared, limit, input,
                                                                                   datumIssues, work, stop));
            // Earlier chart coverage hides coarser datum conflicts at the
            // same position. No-data holes in the finer chart retain the
            // interpretation of the next applicable chart.
            datumMasks.push_back({unavailable, data.coverageWkb});
            // One finer chart covers the tile and its interpolation halo.
            if (std::ranges::any_of(finer, &ChartCoverage::coversTile)) continue;
            if (!data.landWkb.empty() || !data.waterWkb.empty() || !data.coverageWkb.empty()) {
                surfaceMasks.push_back({data.landWkb, data.waterWkb, data.coverageWkb, resolutionGroup});
            }
            relief_profile::count(relief_profile::Counter::controlsConsidered, data.controls.size());
            relief_profile::count(relief_profile::Counter::shorelineSegments, data.shorelines.size());
            for (auto point : data.controls) {
                if (stop.stop_requested()) return {};
                if (!(point.position.y >= limit.south && point.position.y <= limit.north)) continue;
                point.position = rebase(point.position);
                const auto p = point.position;
                if (p.x >= limit.west && p.x <= limit.east &&
                    std::ranges::none_of(finer, [&](const auto& mask) { return mask.covers(p); })) {
                    point.datum = point.datum < datums.size() ? static_cast<std::uint16_t>(firstDatum + point.datum)
                                                              : std::numeric_limits<std::uint16_t>::max();
                    controls.push_back(point);
                }
            }
            for (auto segment : data.shorelines) {
                if (stop.stop_requested()) return {};
                if (std::max(segment.start.y, segment.end.y) < limit.south ||
                    std::min(segment.start.y, segment.end.y) > limit.north) continue;
                const double dx = std::remainder(segment.end.x - segment.start.x, worldWidth);
                segment.start = rebase(segment.start);
                segment.end.x = segment.start.x + dx;
                if (limit.intersects(segmentBounds(segment))) appendUncovered(segment, finer, shorelines, stop);
            }
            if (resolution != input.enc.back().resolution) {
                auto mask = chartCoverage(data.coverageWkb, limit);
                if (!mask) mask = chartCoverage(data.landWkb, limit);
                if (mask) coverage.push_back(std::move(*mask));
            }
        }
        timer.reset();
        const ReliefFrame frame{input.frame, input.model.get(), observationSources};
        if (datumIssues.empty()) datumMasks.clear();
        auto result = prepareReliefMesh(reliefTileBounds(tile), frame, input.rasters, meshIntervals(tile), stop,
                                        controls, shorelines, surfaceMasks, datumMasks, allowOffshoreDecimation);
        result.provenance.insert(result.provenance.end(), std::make_move_iterator(datumIssues.begin()),
                                 std::make_move_iterator(datumIssues.end()));
        return result;
    }

    struct PreparedMesh {
        ReliefMesh mesh;
        bool cached{};
        bool fallback{};
    };

    static bool usableMesh(const ReliefMesh& mesh) {
        return !mesh.indices.empty() || !mesh.shorelines.empty();
    }

    static bool coversTile(const ReliefMesh& mesh, ReliefTile id) {
        const auto bounds = reliefTileBounds(id);
        if (mesh.indices.empty() || mesh.bounds != bounds || mesh.origin != bounds.center()) return false;
        // Only the full, continuous native raster path emits an offshore grid.
        if (mesh.offshoreGrid.width != 0) return true;

        // Verify the two regular triangles in every cell. Refined meshes are
        // allowed to be partial, so wait for those inputs to settle.
        const auto intervals = static_cast<std::uint32_t>(meshIntervals(id));
        const auto side = intervals + 1;
        if (mesh.vertices.size() != side * side || mesh.indices.size() != intervals * intervals * 6) return false;
        const auto width = bounds.east - bounds.west;
        const auto height = bounds.north - bounds.south;
        const auto step = width / intervals;
        const std::span indices(mesh.indices);
        for (std::uint32_t y = 0; y < side; ++y) {
            for (std::uint32_t x = 0; x < side; ++x) {
                const auto nw = y * side + x;
                const auto& vertex = mesh.vertices[nw];
                if (vertex.x != static_cast<float>(x * step - width * 0.5) ||
                    vertex.y != static_cast<float>(height * 0.5 - y * step)) return false;
                if (x == intervals || y == intervals) continue;
                const auto ne = nw + 1, sw = nw + side, se = sw + 1;
                const std::array faces{nw, sw, ne, ne, sw, se};
                if (!std::ranges::equal(indices.subspan((y * intervals + x) * 6, 6), faces)) return false;
            }
        }
        return true;
    }

    PreparedMesh prepareOrLoadMesh(ReliefTile tile, const MeshInput& input, ResourceReservation& work,
                                   std::stop_token stop) const {
        const auto verifyRasters = [&] {
            for (const auto& raster : input.rasters) {
                if (raster.kind != ReliefRasterKind::encDepth && raster.path.extension() == ".tif" &&
                    relief_detail::rawTiffIdentity(raster.path) != raster.identity) {
                    throw harbor::ElevationRasterChanged(raster.path);
                }
            }
        };
        verifyRasters();
        const auto key = input.cacheKey(tile, meshIntervals(tile));
        if (cacheOnly_ && !key) throw std::runtime_error("Relief inputs have no stable cache identity");
        const auto cacheFile = [&](std::string_view suffix) -> fs::path {
            if (!key) return {};
            return cache_ / meshCacheDirectory / (encSourcesFingerprint({}, stop, *key + std::string(suffix)) + ".mesh");
        };
        const auto read = [&](const fs::path& file) -> std::optional<ReliefMesh> {
            if (file.empty() || stop.stop_requested()) return {};
            const relief_profile::Scope reading(relief_profile::Stage::meshCacheRead);
            auto stored = readReliefMesh(file);
            if (!stored || stored->model != (input.model ? input.model->identity() : "none")) {
                return {};
            }
            return stored;
        };
        const auto hit = [&](ReliefMesh mesh) {
            verifyRasters();
            relief_profile::count(relief_profile::Counter::meshCacheHits);
            const bool fallback = mesh.frame != input.frame.id;
            return PreparedMesh{std::move(mesh), true, fallback};
        };
        const auto write = [&](const fs::path& file, const ReliefMesh& mesh) {
            verifyRasters();
            if (file.empty() || stop.stop_requested()) return;
            try {
                const relief_profile::Scope writing(relief_profile::Stage::meshCacheWrite);
                writeReliefMesh(file, mesh);
            } catch (const std::exception&) {
                // A visible mesh is still usable when its cache is unwritable.
                if (cacheOnly_) throw;
            }
        };
        const auto build = [&](const MeshInput& candidate) {
            const auto reserved = work.bytes();
            relief_profile::count(relief_profile::Counter::meshesBuilt);
            auto result = buildMesh(tile, candidate, work, stop, offshoreRasterOnly(input));
            verifyRasters();
            const auto faces = result.indices.size() / 3;
            relief_profile::count(relief_profile::Counter::trianglesBuilt, faces);
            if (!result.offshoreGrid.elevations.empty()) {
                const auto intervals = static_cast<std::size_t>(meshIntervals(tile));
                relief_profile::count(relief_profile::Counter::offshoreTrianglesSaved,
                                      2 * intervals * intervals - faces);
            }
            work.shrink(reserved);
            return result;
        };
        const auto primaryFile = cacheFile({});
        auto primary = read(primaryFile);
        if (primary && primary->frame != input.frame.id) primary.reset();
        const bool cachedPrimary = primary.has_value();
        const bool coastalOnly = coastalPreviewOnly(input);
        if (primary && (!primary->indices.empty() || coastalOnly)) return hit(std::move(*primary));

        struct Alternative {
            VerticalDatum frame;
            bool terrainOnly;
            fs::path file;
        };
        std::vector<Alternative> alternatives;
        const auto addAlternative = [&](const ReliefRaster& raster, bool terrainOnly) {
            // An approximate native surface may shade the draft. Choosing
            // its datum as an alternate physical frame would bypass the
            // requirement for a verified conversion from the primary frame.
            if (raster.kind == ReliefRasterKind::encDepth || !raster.datum.known() ||
                raster.nativePreview != ReliefNativePreview::none ||
                (!terrainOnly && raster.datum == input.frame) || std::ranges::any_of(alternatives, [&](const auto& a) {
                    return a.frame == raster.datum && a.terrainOnly == terrainOnly;
                })) return;
            const auto suffix = (terrainOnly ? "|terrain-native-v1=" : "|relief-native-v1=") + raster.datum.id;
            alternatives.push_back({raster.datum, terrainOnly, cacheFile(suffix)});
        };
        for (const auto& raster : input.rasters) addAlternative(raster, false);
        // An undocumented chart's incompatible heights or masks can withhold the
        // whole surface. If even a native frame cannot retain them, show regional
        // terrain independently of the chart and report the missing input.
        if (!input.frame.known() && !input.enc.empty()) {
            for (const auto& raster : input.rasters) addAlternative(raster, true);
        }
        for (const auto& alternative : alternatives) {
            auto stored = read(alternative.file);
            if (stored && stored->frame == alternative.frame.id && !stored->indices.empty()) return hit(std::move(*stored));
        }
        // An older cache may contain a shoreline-only preferred mesh without
        // having tried the native terrain alternatives. Remember the outcome
        // separately so warm runs do not resample rasters for those tiles.
        const auto shorelineFile = alternatives.empty() ? primaryFile : cacheFile("|shoreline-after-native-v1");
        if (alternatives.empty()) {
            if (primary && !primary->shorelines.empty()) return hit(std::move(*primary));
        } else if (auto stored = read(shorelineFile); stored && stored->indices.empty() && !stored->shorelines.empty() &&
                   (stored->frame == input.frame.id || std::ranges::any_of(alternatives, [&](const auto& alternative) {
                        return stored->frame == alternative.frame.id;
                    }))) {
            return hit(std::move(*stored));
        }

        std::size_t largest = 0;
        for (const auto& raster : input.rasters) {
            if (raster.footprint.empty()) continue;
            const auto size = fs::file_size(raster.footprint);
            if (size == 0 || size > (8U << 20)) throw std::runtime_error("Invalid relief raster coverage");
            largest = std::max(largest, static_cast<std::size_t>(size));
        }
        if (!work.tryGrow(largest * 8)) throw ResourcePressure("Relief raster coverage geometry");
        if (!primary) {
            primary = build(input);
            if (!primary->indices.empty()) {
                write(primaryFile, *primary);
                return {std::move(*primary), false, false};
            }
        }
        std::optional<ReliefMesh> nativeShoreline;
        for (const auto& alternative : alternatives) {
            if (stop.stop_requested()) break;
            auto candidate = input;
            candidate.frame = alternative.frame;
            if (alternative.terrainOnly) {
                candidate.enc.clear();
                std::erase_if(candidate.rasters, [](const auto& raster) { return raster.kind == ReliefRasterKind::encDepth; });
            }
            auto mesh = build(candidate);
            if (mesh.indices.empty()) {
                if (!nativeShoreline && primary->shorelines.empty() && !mesh.shorelines.empty()) {
                    nativeShoreline = std::move(mesh);
                }
                continue;
            }
            if (alternative.terrainOnly) {
                for (const auto& layer : input.enc) {
                    const auto& chart = *layer.data;
                    mesh.provenance.push_back({chart.name + " chart elevations", chart.datums.depthRaster.id,
                                               DatumStatus::unavailable});
                }
            }
            write(alternative.file, mesh);
            return {std::move(mesh), false, true};
        }
        if (nativeShoreline) {
            write(shorelineFile, *nativeShoreline);
            return {std::move(*nativeShoreline), false, true};
        }
        if (!primary->shorelines.empty()) {
            write(shorelineFile, *primary);
            return {std::move(*primary), cachedPrimary, false};
        }
        if ((!cacheOnly_ || coastalOnly) && !cachedPrimary) write(primaryFile, *primary);
        return {std::move(*primary), false, false};
    }

    void prepareMesh(Tile& tile) {
        std::unique_lock lock(mutex_);
        const auto token = tile.prepareStop.get_token();
        if (!cancelled_ && !token.stop_requested() && active(tile) && tile.visible && canPrepareMesh(tile)) {
            // Collect the newest inputs as the task starts. A fast-arriving
            // second raster can refine the mesh without building it twice.
            auto input = inputs(tile);
            const auto charted = cachedWorld_ && hasApplicableEnc(tile.id);
            lock.unlock();
            std::optional<relief_profile::Scope> timer;
            std::shared_ptr<const ReliefMesh> mesh;
            ReliefDatumSummary summary;
            std::string error;
            fs::path changedRaster;
            std::string cachedStatus;
            bool skipped = false;
            bool limited = false;
            bool normalized = false;
            bool fallback = false;
            bool fullSurface = false;
            std::size_t residencyWorkingSet = 0;
            try {
                if (cachedWorld_ && !charted && input.enc.empty() && input.rasters.size() == 1) {
                    const auto& raster = input.rasters.front();
                    if (const auto provider = regionalTerrainProvider(raster)) {
                        const TerrainTileId id{tile.id.zoom, tile.id.x, tile.id.y};
                        if (const auto base = cachedWorld_->load(id, token)) {
                            const auto detail = cachedTerrain_.load(*base, {tile.id, {{*provider, raster}},
                                input.frame, input.model, false}, token);
                            normalized = detail.persisted;
                            if (normalized) cachedStatus = detail.cached ? "cached heightfield" : "normalized heightfield";
                        }
                    }
                }
                if (!normalized && !token.stop_requested() && (!input.rasters.empty() || !input.enc.empty())) {
                    timer.emplace(relief_profile::Stage::meshPrepare);
                    // Grid work includes warped raster buffers, normals and
                    // cell masks. ENC refinement is estimated separately.
                    ResourceReservation rasterWork, topologyWork;
                    if (resources_) {
                        const bool marine = std::ranges::any_of(input.rasters, [](const auto& raster) {
                            return isMarinePreview(raster.nativePreview);
                        });
                        const bool estimated = std::ranges::any_of(input.rasters, [](const auto& raster) {
                            return raster.nativePreview == ReliefNativePreview::estimatedCoastalWater;
                        });
                        const auto side = static_cast<std::size_t>(meshIntervals(tile.id)) + (marine ? 7 : 5);
                        auto raster = resources_->tryReserve(ResourceKind::elevation,
                            512 * 1024 + side * side * (152 + (marine ? 1 : 0) + (estimated ? 5 : 0)));
                        if (!raster) throw ResourcePressure("Relief raster working memory");
                        rasterWork = std::move(*raster);
                        auto topology = resources_->tryReserve(ResourceKind::topology,
                            side * side * 96 + input.enc.size() * 512 * 1024);
                        if (!topology) throw ResourcePressure("Relief topology working memory");
                        topologyWork = std::move(*topology);
                    }
                    auto [result, stored, usedFallback] = prepareOrLoadMesh(tile.id, input, topologyWork, token);
                    fallback = usedFallback;
                    const bool usable = usableMesh(result);
                    if (cacheOnly_) {
                        if (usable) {
                            cachedStatus = stored ? "cached" : "prepared";
                        } else if (coastalPreviewOnly(input)) {
                            skipped = true;
                            cachedStatus = "no drawable coastal coverage";
                        } else {
                            throw std::runtime_error("No usable relief surface can be prepared");
                        }
                    } else {
                        // Even a tile left without a surface reports the sources it left out.
                        summary = summarize(result);
                    }
                    if (!cacheOnly_ && usable) {
                        fullSurface = !viewportOnly_ && coversTile(result, tile.id);
                        ResourceReservation charge;
                        if (resources_) {
                            const auto bytes = meshBytes(result);
                            auto admitted = resources_->tryReserve(ResourceKind::relief, bytes);
                            if (!admitted) {
                                residencyWorkingSet = bytes + rasterWork.bytes() + topologyWork.bytes();
                                throw ResourcePressure("Relief mesh residency");
                            }
                            charge = std::move(*admitted);
                        }
                        struct ManagedMesh {
                            ResourceReservation charge;
                            ReliefMesh mesh;
                        };
                        auto held = std::make_shared<ManagedMesh>(ManagedMesh{std::move(charge), std::move(result)});
                        mesh = std::shared_ptr<const ReliefMesh>(held, &held->mesh);
                    }
                }
            } catch (const harbor::ElevationRasterChanged& failure) {
                changedRaster = failure.path;
            } catch (const ResourcePressure& failure) {
                error = failure.what();
                limited = true;
            } catch (const std::exception& failure) {
                error = failure.what();
            }
            timer.reset();
            lock.lock();
            if (!changedRaster.empty() && !cancelled_ && !token.stop_requested() && active(tile)) {
                const auto source = std::ranges::find(input.rasters, changedRaster, &ReliefRaster::path);
                for (auto& part : tile.parts) {
                    if (source == input.rasters.end() || !std::erase(part.rasters, *source)) continue;
                    if (part.phase != Phase::checking && part.phase != Phase::loading) part.phase = Phase::unchecked;
                    tile.input.reset();
                    tile.cachedResult = {};
                    terrainInputsChanged();
                }
                relief_profile::count(relief_profile::Counter::meshesDiscarded);
            } else if (!cancelled_ && !token.stop_requested() && active(tile) && tile.visible) {
                if (!cacheOnly_ && !error.empty() && !warnedMesh_) {
                    std::cerr << "Relief mesh: " << error << '\n';
                    warnedMesh_ = true;
                }
                // Show the first complete mesh while any newer inputs wait.
                // Keep an existing mesh until a replacement uses those inputs.
                // A mesh in a datum frame or model the newest inputs no longer
                // use is superseded: it is never published.
                const auto& current = inputs(tile);
                const bool latest = input == current;
                if (latest || (mesh && !fallback && compatiblePreview(input, current) &&
                               (!tile.mesh || !compatiblePreview(tile, current)))) {
                    const bool failed = !error.empty();
                    if (cacheOnly_ || cachedWorld_) {
                        tile.cachedResult = {!cachedStatus.empty() && !skipped, limited,
                                             failed ? std::move(error) : std::move(cachedStatus), skipped, normalized};
                    }
                    if (limited) {
                        rememberResourceBlock(tile.resourceBlock, residencyWorkingSet);
                        tile.rejected = std::move(input);
                        // A relief reservation can be refused below the general
                        // high-water mark. Retry only if reclaim releases memory.
                        if (residencyWorkingSet && reclaimOffscreenMesh()) {
                            retryBlockedResources(resources_->snapshot());
                        }
                    } else {
                        tile.preparationFailed = failed;
                        tile.datum = std::move(summary);
                        holdMesh(tile, std::move(mesh), fullSurface);
                        tile.fallbackMesh = fallback;
                        tile.prepared = std::move(input);
                        tile.rejected.reset();
                        tile.resourceBlock.reset();
                    }
                    if (!cacheOnly_ && !normalized) relief_profile::count(relief_profile::Counter::meshesPublished);
                    publish();
                } else {
                    relief_profile::count(relief_profile::Counter::meshesDiscarded);
                }
            } else {
                relief_profile::count(relief_profile::Counter::meshesDiscarded);
            }
        }
        preparingTiles_.erase(tile.id);
        preparationFinished();
    }

    WorkerPool& preparation_;
    std::shared_ptr<ResourceManager> resources_;
    fs::path cache_;
    bool offline_;
    bool viewportOnly_;
    unsigned prefetchNm_;
    const bool cacheOnly_;
    std::function<void()> wake_;
    std::shared_ptr<const VerticalDatumModel> fixedModel_;
    std::shared_ptr<const VerticalDatumModel> localModel_;
    std::chrono::steady_clock::duration vdatumRetry_;
    ReliefDownload download_;
    std::chrono::steady_clock::duration rasterRetry_;
    ReliefProviderSelection enabledSources_;
    const bool avoidDuplicateGlobal_;
    const bool publishTerrainInputs_;
    decltype(ReliefRasterSource::useTerrainHeightfield) useTerrainHeightfield_;
    std::unique_ptr<WorldTerrainSource> cachedWorld_;
    RegionalTerrainStore cachedTerrain_;
    ReliefProviderSelection readsSources_{};
    VdatumSeparations separations_;
    std::shared_ptr<ReliefInventory> inventory_;
    std::mutex mutex_;
    std::condition_variable_any changed_;
    Activity charts_{Activity::visible};
    bool shown_{};
    bool reserving_{};
    bool cancelled_{};
    bool warnedMesh_{};
    std::size_t preparing_{};
    std::size_t waiting_{};
    std::vector<std::optional<Scheduler::JobId>> preparationJobs_;
    std::optional<std::chrono::steady_clock::time_point> admissionRetry_;
    std::optional<std::uint64_t> checkedResourceRelease_;
    std::optional<ViewRequest> lastRequest_;
    std::vector<ReliefTile> ids_, visible_;
    std::map<ReliefTile, std::shared_ptr<Tile>> tiles_;
    std::vector<std::shared_ptr<Tile>> ordered_;
    std::vector<std::shared_ptr<EncPart>> enc_;
    // The registry enc_ was last selected from. Its generation says when its
    // cells change, so an update that keeps them and the visible tiles
    // reorders enc_ instead of scanning every source the registry has seen.
    struct SourceScan {
        const EncReliefCell* cells{};
        std::size_t count{};
        std::optional<std::uint64_t> generation;
    } scan_;
    std::set<ReliefTile> preparingTiles_;
    std::set<EncReliefKey> preparingCells_;
    std::optional<ReliefUpdate> update_;
    std::shared_ptr<const RegionalReliefCoverage> terrainInputs_;
    bool terrainInputsDirty_{};
    std::optional<PresentedLevel> presented_;
    bool levelPreview_{};
    bool updateUsesLevelPreview_{};
    std::optional<ReliefUpdate> pendingStitch_;
    std::vector<std::pair<ReliefTile, std::shared_ptr<const ReliefMesh>>> stitchedBases_;
    ReliefStitchResult stitched_;
    std::stop_source stitchStop_;
    std::uint64_t stitchGeneration_{};
    std::optional<Scheduler::JobId> stitchJob_;
    bool stitching_{};
    std::optional<ResourceBlock> stitchResourceBlock_;
    bool retryStitch_{};
    std::array<std::jthread, sources.size()> downloaders_;
    std::jthread datumLoader_;
};

bool EncReliefSources::add(const Chart& chart) {
    if (chart.rasterPage || (chart.encSource.path.empty() && !chart.generation)) return false;
    EncReliefCell cell{chart.name, chart.bounds, chart.encSource, chart.compilationScale, chart.usageBand,
                       chart.generation};
    const auto key = [](const EncReliefCell& entry) {
        const auto origin = entry.generation ? std::string_view(entry.generation->version().source) :
                                               std::string_view(entry.source.path.native());
        const auto member = entry.generation ? std::string_view(entry.generation->version().member) : std::string_view{};
        const auto index = entry.generation ? std::nullopt : entry.source.archiveIndex;
        return std::tuple{std::string_view(entry.name), origin, member, index};
    };
    const auto position = std::ranges::lower_bound(cells_, key(cell), {}, key);
    if (position != cells_.end() && key(*position) == key(cell)) {
        auto& existing = *position;
        const bool sameGeneration = existing.generation && cell.generation
            ? existing.generation->version() == cell.generation->version() : existing.generation == cell.generation;
        if (sameGeneration && existing.source == cell.source && existing.compilationScale == cell.compilationScale &&
            existing.usageBand == cell.usageBand && existing.bounds == cell.bounds) {
            return false;
        }
        existing = std::move(cell);
    } else {
        cells_.insert(position, std::move(cell));
    }
    ++generation_;
    return true;
}

ReliefLoader::ReliefLoader(WorkerPool& preparation, fs::path cacheDirectory,
                           bool offline, bool viewportOnly, unsigned prefetchNm,
                           std::function<void()> wake, ReliefDatumSource datums, ReliefRasterSource rasters,
                           std::shared_ptr<ResourceManager> resources)
    : impl_(std::make_unique<Impl>(preparation, std::move(cacheDirectory), offline, viewportOnly, prefetchNm,
                                  std::move(wake), std::move(datums), std::move(rasters), std::move(resources))) {}

ReliefLoader::~ReliefLoader() = default;

bool ReliefLoader::requestViewport(View view, Point logicalSize, Activity charts, bool enabled,
                                   std::span<const EncReliefCell> encCells) {
    return impl_->request(view, logicalSize, charts, enabled, encCells, std::nullopt);
}

bool ReliefLoader::requestViewport(View view, Point logicalSize, Activity charts, bool enabled,
                                   const EncReliefSources& encSources) {
    return impl_->request(view, logicalSize, charts, enabled, encSources.cells(), encSources.generation());
}

std::optional<ReliefUpdate> ReliefLoader::take() { return impl_->take(); }
std::shared_ptr<const RegionalReliefCoverage> ReliefLoader::takeTerrainInputs() { return impl_->takeTerrainInputs(); }
void ReliefLoader::terrainPresentationChanged() { impl_->terrainPresentationChanged(); }
void ReliefLoader::wait() { impl_->wait(); }
void ReliefLoader::cancel() { impl_->cancel(); }

ReliefPreparationResult prepareCachedRelief(WorkerPool& preparation, const fs::path& cache,
    std::span<const EncReliefCell> cells, ReliefDatumSource datums, std::shared_ptr<ResourceManager> resources,
    const ReliefDownloadProgress& progress, std::stop_token stop, bool normalize) {
    const auto cached = cachedReliefTiles(cache, stop);
    const auto checkStop = [&] {
        if (stop.stop_requested()) throw std::runtime_error("Cached relief preparation canceled");
    };
    checkStop();
    if (cached.empty()) return {};
    const std::vector<ReliefTile> tiles(cached.begin(), cached.end());
    ReliefLoader::Impl loader(preparation, cache, true, true, 0, {}, std::move(datums),
                              ReliefRasterSource{.prewarmHeightfields = normalize}, std::move(resources), true);
    const std::stop_callback cancel(stop, [&loader] { loader.cancel(); });
    const auto batchSize = std::min<std::size_t>(preparation.size(), maxVisible);
    ReliefPreparationResult outcome{.total = tiles.size()};
    for (std::size_t first = 0; first < tiles.size();) {
        auto last = first + 1;
        // The datum worker handles visible tiles at a single zoom.
        while (last < tiles.size() && last - first < batchSize && tiles[last].zoom == tiles[first].zoom) ++last;
        const auto batch = std::span(tiles).subspan(first, last - first);
        loader.requestCachedTiles(batch, cells);
        loader.wait();
        checkStop();
        std::vector<ReliefLoader::Impl::CachedResult> results;
        results.reserve(batch.size());
        for (const auto tile : batch) results.push_back(loader.cachedResult(tile));
        for (std::size_t i = 0; i < batch.size(); ++i) {
            const auto tile = batch[i];
            auto& result = results[i];
            if (result.limited && batch.size() > 1) {
                // Retire the batch inputs and try the limited tile alone.
                loader.requestCachedTiles({}, {});
                loader.requestCachedTiles(batch.subspan(i, 1), cells);
                loader.wait();
                checkStop();
                result = loader.cachedResult(tile);
            }
            outcome.ready += result.ready;
            outcome.skipped += result.skipped;
            outcome.normalized += result.normalized;
            if (progress) {
                const auto label = reliefTileLabel(tile) +
                    (result.ready || result.skipped ? " " : " failed. ") + result.status;
                progress(first + i + 1, tiles.size(), label);
            }
            checkStop();
        }
        first = last;
    }
    return outcome;
}

} // namespace chart
