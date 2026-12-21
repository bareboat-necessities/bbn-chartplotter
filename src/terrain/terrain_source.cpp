/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "platform/files.hpp"
#include "terrain/terrain_source.hpp"

#include "relief/world_relief.hpp"
#include "scheduler/resource_manager.hpp"
#include "terrain/terrain_store.hpp"
#include "terrain/terrain_trace.hpp"
#include "terrain/world_elevation_raster.hpp"
#include "cache/cache_file.hpp"
#include "cache/source_fingerprint.hpp"

#include <cpl_error.h>
#include <openssl/evp.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <charconv>
#include <cmath>
#include <condition_variable>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <limits>
#include <map>
#include <mutex>
#include <numbers>
#include <sstream>
#include <stdexcept>
#include <sys/stat.h>
#include <utility>
#include <vector>

namespace chart {
namespace {

namespace fs = std::filesystem;
using terrain::WorldElevationRaster;

int modulo(int value, int modulus) {
    const int remainder = value % modulus;
    return remainder < 0 ? remainder + modulus : remainder;
}

constexpr int samplingIntervals = 2 * HeightTile::intervals;
constexpr int samplingHalo = 2 * HeightTile::halo;
constexpr int samplingSide = samplingIntervals + 1 + 2 * samplingHalo;
constexpr std::string_view normalizationVersion = "world-heightfield-area-v3";

// Source pixels are centred at integer coordinates. Small footprints use
// bilinear reconstruction. Larger footprints integrate the area of each
// covered source pixel before decimation.
struct SampleWindow {
    int first, last, nearest;
    double firstWeight, lastWeight;

    double weight(int pixel) const {
        if (pixel == first) return firstWeight;
        if (pixel == last) return lastWeight;
        return 1.0;
    }
};

using SampleAxis = std::array<SampleWindow, samplingSide>;
using SampleGrid = std::array<std::int16_t, samplingSide * samplingSide>;

SampleWindow sampleWindow(double center, double footprint) {
    const auto nearest = static_cast<int>(std::floor(center + 0.5));
    if (footprint <= 1.0) {
        const auto first = static_cast<int>(std::floor(center));
        const auto fraction = center - first;
        return {first, first + (fraction > 0), nearest, 1 - fraction, fraction};
    }
    const double lower = center - footprint * 0.5;
    const double upper = center + footprint * 0.5;
    const auto first = static_cast<int>(std::floor(lower + 0.5));
    const auto last = static_cast<int>(std::ceil(upper - 0.5));
    return {first, last, nearest, first + 0.5 - lower, upper - (last - 0.5)};
}

SampleAxis longitudeSamples(TerrainTileId id, const WorldElevationRaster& raster) {
    const int count = (1 << id.zoom) * samplingIntervals;
    const double footprint = 720.0 / (count * raster.projection[1]);
    SampleAxis result{};
    for (int i = 0; i < samplingSide; ++i) {
        const int unwrapped = id.x * samplingIntervals + i - samplingHalo;
        const int canonical = modulo(unwrapped, count);
        const auto longitude = 360.0 * canonical / count - 180.0;
        auto sample = sampleWindow(raster.column(longitude), footprint);
        // Wrap only indices. The footprint and interpolation weights on the
        // two tiles sharing the antimeridian are identical.
        const int offset = ((unwrapped - canonical) / count) * raster.columns;
        sample.first += offset;
        sample.last += offset;
        sample.nearest += offset;
        result[i] = sample;
    }
    return result;
}

SampleAxis latitudeSamples(TerrainTileId id, const WorldElevationRaster& raster) {
    const int count = (1 << id.zoom) * samplingIntervals;
    constexpr double pi = std::numbers::pi;
    const auto rowAt = [&](int y) {
        const auto mercator = pi * (1.0 - 2.0 * std::clamp(y, 0, count) / count);
        return raster.row(std::atan(std::sinh(mercator)) * (180.0 / pi));
    };
    SampleAxis result{};
    for (int i = 0; i < samplingSide; ++i) {
        const int y = std::clamp(id.y * samplingIntervals + i - samplingHalo, 0, count);
        const auto center = rowAt(y);
        auto sample = sampleWindow(center, rowAt(y + 1) - rowAt(y - 1));
        if (sample.first < 0) {
            sample.firstWeight += -sample.first - 1 + sample.weight(0);
            sample.first = 0;
        }
        if (sample.last >= raster.rows) {
            const int end = raster.rows - 1;
            sample.lastWeight += sample.last - raster.rows + sample.weight(end);
            sample.last = end;
        }
        result[i] = sample;
    }
    return result;
}

struct FilteredHeight {
    double heights[2]{};
    double weights[2]{};
    float nearest{};

    void add(float elevation, double weight) {
        const bool land = elevation > 0;
        heights[land] += elevation * weight;
        weights[land] += weight;
    }

    void add(const FilteredHeight& row, double weight, bool center) {
        if (center) nearest = row.nearest;
        for (int kind = 0; kind < 2; ++kind) {
            heights[kind] += row.heights[kind] * weight;
            weights[kind] += row.weights[kind] * weight;
        }
    }

    std::int16_t height(const WorldElevationRaster& raster) const {
        if (!raster.valid(nearest)) return HeightTile::noData;
        const bool land = nearest > 0;
        const auto value = std::lround(weights[land] > 0 ? heights[land] / weights[land] : nearest);
        return static_cast<std::int16_t>(land ? std::max(value, 1L) : value);
    }
};

using FilteredRow = std::array<FilteredHeight, samplingSide>;
using FilteredGrid = std::array<FilteredRow, samplingSide>;

FilteredRow filterRow(const WorldElevationRaster& raster, const float* line, const SampleAxis& axis, int west) {
    FilteredRow filtered{};
    for (int i = 0; i < samplingSide; ++i) {
        auto& output = filtered[i];
        output.nearest = line[axis[i].nearest - west];
        for (int column = axis[i].first; column <= axis[i].last; ++column) {
            const float elevation = line[column - west];
            if (raster.valid(elevation)) output.add(elevation, axis[i].weight(column));
        }
    }
    return filtered;
}

std::optional<SampleGrid> sampleTile(const WorldElevationRaster& raster, TerrainTileId id,
                                     const ResourceManager* resources, std::mutex* readMutex,
                                     std::stop_token stop) {
    const terrain_trace::Scope sampling("world_elevation_sampling", id);
    const auto x = longitudeSamples(id, raster);
    const auto y = latitudeSamples(id, raster);
    const auto west = std::ranges::min(x, {}, &SampleWindow::first).first;
    const auto width = std::ranges::max(x, {}, &SampleWindow::last).last - west + 1;
    const auto north = std::ranges::min(y, {}, &SampleWindow::first).first;
    const auto height = std::ranges::max(y, {}, &SampleWindow::last).last - north + 1;
    constexpr std::size_t maximumBlockSamples = 1'100'000;
    const auto samplesInBlock = static_cast<std::size_t>(width) * height;
    bool wholeBlock = samplesInBlock <= maximumBlockSamples;
    std::optional<ResourceReservation> reservation;
    if (resources) {
        const auto nativeReadBuffer = raster.canReadConcurrently() ? width * sizeof(std::int16_t) : 0;
        const auto reserve = [&](std::size_t samples, std::size_t filters) {
            return resources->tryReserve(ResourceKind::elevation, sizeof(SampleGrid) + filters + nativeReadBuffer +
                samples * (sizeof(float) + sizeof(std::uint8_t)));
        };
        if (wholeBlock) reservation = reserve(samplesInBlock, sizeof(FilteredGrid) + sizeof(FilteredRow));
        if (!reservation) {
            wholeBlock = false;
            reservation = reserve(width, sizeof(FilteredRow) * 2);
        }
        if (!reservation) throw ResourcePressure("Terrain normalization working memory");
    }
    std::vector<float> values(wholeBlock ? samplesInBlock : static_cast<std::size_t>(width));
    const auto read = [&](int row, int lines) {
        std::unique_lock<std::mutex> lock;
        if (readMutex) {
            const auto waiting = terrain_trace::now();
            lock = std::unique_lock(*readMutex);
            terrain_trace::duration("world_raster_lock_wait", waiting, id);
        }
        if (stop.stop_requested()) return false;
        const auto started = terrain_trace::now();
        const bool available = raster.read(west, row, width, lines, values.data(), width, stop);
        terrain_trace::duration("world_raster_block_read", started, id,
                                available ? static_cast<std::int64_t>(width) * lines * sizeof(float) : 0);
        return available;
    };
    SampleGrid result{};
    const auto writeRow = [&](const FilteredRow& filtered, int index) {
        for (int i = 0; i < samplingSide; ++i) result[index * samplingSide + i] = filtered[i].height(raster);
    };
    const auto accumulate = [&](FilteredRow& destination, const FilteredRow& row, int pixel, int sample) {
        const auto weight = y[sample].weight(pixel);
        const bool center = pixel == y[sample].nearest;
        for (int i = 0; i < samplingSide; ++i) destination[i].add(row[i], weight, center);
    };

    if (wholeBlock) {
        if (!read(north, height)) return {};
        const auto filtered = std::make_unique<FilteredGrid>();
        // Reuse each horizontally filtered native row across the overlapping
        // latitude footprints.
        int first = 0;
        for (int pixel = north; pixel < north + height; ++pixel) {
            if (stop.stop_requested()) return {};
            while (first < samplingSide && y[first].last < pixel) ++first;
            if (first == samplingSide || y[first].first > pixel) continue;
            const auto row = filterRow(raster, values.data() + static_cast<std::size_t>(pixel - north) * width, x, west);
            for (int j = first; j < samplingSide && y[j].first <= pixel; ++j) {
                if (pixel <= y[j].last) accumulate((*filtered)[j], row, pixel, j);
            }
        }
        for (int j = 0; j < samplingSide; ++j) writeRow((*filtered)[j], j);
        return result;
    }

    int previous = -1;
    FilteredRow row{};
    for (int j = 0; j < samplingSide; ++j) {
        FilteredRow filtered{};
        for (int pixel = y[j].first; pixel <= y[j].last; ++pixel) {
            if (stop.stop_requested()) return {};
            if (pixel != previous) {
                if (!read(pixel, 1)) return {};
                row = filterRow(raster, values.data(), x, west);
                previous = pixel;
            }
            accumulate(filtered, row, pixel, j);
        }
        writeRow(filtered, j);
    }
    return result;
}

float geometricError(const SampleGrid& samples) {
    const auto height = [&](int x, int y) {
        return samples[(y + samplingHalo) * samplingSide + x + samplingHalo];
    };
    float error = 0;
    for (int y = 0; y <= samplingIntervals; ++y) {
        for (int x = 0; x <= samplingIntervals; ++x) {
            const bool oddX = x % 2 != 0;
            const bool oddY = y % 2 != 0;
            if (!oddX && !oddY) continue;
            const auto actual = height(x, y);
            // The regular grid splits each cell along its northeast to
            // southwest diagonal. The halfway knot lies on a single edge.
            const auto first = height(x + (oddY ? oddX : -1), y - oddY);
            const auto second = height(x + (oddY ? -oddX : 1), y + oddY);
            if (actual == HeightTile::noData || first == HeightTile::noData || second == HeightTile::noData) continue;
            const float predicted = (first + second) * 0.5F;
            error = std::max(error, std::abs(actual - predicted));
        }
    }
    return error;
}

enum class WorldDatum { unverified, gebco, egm2008 };

WorldDatum referenceDatum(const WorldElevationRaster& raster, bool bundled) {
    const auto* doi = raster.data->GetMetadataItem("NC_GLOBAL#identifier_product_doi");
    if (bundled || (doi && std::string_view(doi).find("4f68d5c7-45eb-f999-e063-7086abc036fa") != std::string_view::npos)) {
        return WorldDatum::gebco;
    }
    const auto* verticalDatum = raster.data->GetMetadataItem("VERTICAL_DATUM");
    return verticalDatum && std::string_view(verticalDatum) == "EGM2008" ? WorldDatum::egm2008 : WorldDatum::unverified;
}

TerrainTileProvenance provenance(WorldDatum datum, double nativeSpacing) {
    const bool gebco = datum == WorldDatum::gebco;
    return TerrainTileProvenance{
        .source = gebco ? "GEBCO" : "Imported worldwide grid",
        .version = gebco ? "2026" : "",
        .datum = gebco ? "Approximate mean sea level" :
                         (datum == WorldDatum::egm2008 ? "EGM2008" : "Unverified source datum"),
        .resolutionMetres = static_cast<float>(nativeSpacing * metersPerDegree),
        .datumStatus = datum == WorldDatum::egm2008 ? TerrainDatumStatus::native : TerrainDatumStatus::approximate,
    };
}

std::shared_ptr<const HeightTile> normalize(const WorldElevationRaster& raster, TerrainTileId id,
                                            const TerrainTileProvenance& source, const SharedName& generation,
                                            const ResourceManager* resources, std::mutex* readMutex,
                                            std::stop_token stop) {
    const auto samples = sampleTile(raster, id, resources, readMutex, stop);
    if (!samples) return {};
    const terrain_trace::Scope metadata("world_elevation_normalization", id);
    auto tile = std::make_shared<HeightTile>();
    tile->id = id;
    std::uint16_t validSamples = 0;
    for (int y = 0; y < HeightTile::side; ++y) {
        for (int x = 0; x < HeightTile::side; ++x) {
            const auto value = (*samples)[2 * y * samplingSide + 2 * x];
            const int index = y * HeightTile::side + x;
            tile->elevations[index] = value;
            if (value != HeightTile::noData) {
                tile->classification[index] = value > 0 ? TerrainSurface::land : TerrainSurface::water;
                ++validSamples;
            }
        }
    }
    tile->maximumError = geometricError(*samples);
    tile->provenance = source;
    const double northing = terrainTileSample(id, 0, HeightTile::intervals / 2).y;
    const double groundSample = worldWidth / ((1 << id.zoom) * HeightTile::intervals) /
                                std::cosh(northing * (2 * std::numbers::pi / worldWidth));
    tile->provenance.effectiveResolutionMetres = std::max(source.resolutionMetres, static_cast<float>(groundSample));
    if (validSamples) {
        tile->contributions.push_back({
            .source = source.source, .generation = generation, .datum = source.datum,
            .nativeResolutionMetres = source.resolutionMetres, .uncertaintyMetres = source.uncertaintyMetres,
            .datumStatus = source.datumStatus, .sampleCount = validSamples,
        });
    }
    return tile;
}

bool coversTile(const HeightTile& tile) {
    return std::ranges::none_of(tile.elevations, [](auto elevation) { return elevation == HeightTile::noData; });
}

bool compatibleDatum(const TerrainTileProvenance& high, const TerrainTileProvenance& low) {
    if (high.datum != low.datum) return false;
    // GEBCO layers are reduced or native representations of the same
    // nominal reference. A generic import without identified datum cannot
    // contribute samples to a surface from another file.
    return (high.datumStatus == TerrainDatumStatus::native && low.datumStatus == TerrainDatumStatus::native) ||
           (high.source == "GEBCO" && low.source == "GEBCO" && high.version == low.version);
}

void mergeSamples(HeightTile& tile, const HeightTile& donor) {
    if (donor.contributions.empty()) return;
    const auto sourceIndex = static_cast<std::uint8_t>(tile.contributions.size());
    auto source = donor.contributions.front();
    source.sampleCount = 0;
    for (std::size_t index = 0; index < tile.elevations.size(); ++index) {
        if (tile.elevations[index] != HeightTile::noData || donor.elevations[index] == HeightTile::noData) continue;
        if (tile.sampleSources.empty()) {
            tile.sampleSources.resize(tile.elevations.size());
            for (std::size_t i = 0; i < tile.elevations.size(); ++i) {
                tile.sampleSources[i] = tile.elevations[i] == HeightTile::noData ? HeightTile::unknownSource : 0;
            }
        }
        tile.elevations[index] = donor.elevations[index];
        tile.classification[index] = donor.classification[index];
        tile.sampleSources[index] = sourceIndex;
        ++source.sampleCount;
    }
    if (!source.sampleCount) return;
    tile.contributions.push_back(std::move(source));
    tile.maximumError = std::max(tile.maximumError, donor.maximumError);
    tile.provenance.effectiveResolutionMetres =
        std::max(tile.provenance.effectiveResolutionMetres, donor.provenance.effectiveResolutionMetres);
}

void includeCompositionError(HeightTile& tile) {
    if (tile.contributions.size() < 2) return;
    for (int y = 0; y <= HeightTile::intervals; ++y) {
        for (int x = 0; x <= HeightTile::intervals; ++x) {
            const bool oddX = x % 2 != 0;
            const bool oddY = y % 2 != 0;
            if (!oddX && !oddY) continue;
            const auto actual = tile.elevations[HeightTile::sampleIndex(x, y)];
            const auto first = tile.elevations[HeightTile::sampleIndex(x + (oddY ? oddX : -1), y - oddY)];
            const auto second = tile.elevations[HeightTile::sampleIndex(x + (oddY ? -oddX : 1), y + oddY)];
            if (actual == HeightTile::noData || first == HeightTile::noData || second == HeightTile::noData) continue;
            tile.maximumError = std::max(tile.maximumError, std::abs(actual - (first + second) * 0.5F));
        }
    }
}

template<class T, std::size_t Size>
class IdleConnections {
public:
    std::unique_ptr<T> take() {
        const std::lock_guard lock(mutex_);
        for (auto& connection : connections_) {
            if (connection) return std::move(connection);
        }
        return {};
    }

    void give(std::unique_ptr<T> connection) {
        if (!connection) return;
        const std::lock_guard lock(mutex_);
        for (auto& slot : connections_) {
            if (!slot) {
                slot = std::move(connection);
                return;
            }
        }
    }

private:
    std::mutex mutex_;
    std::array<std::unique_ptr<T>, Size> connections_;
};


std::string packagedGeneration(const fs::path& path) {
    std::ifstream file(path, std::ios::binary);
    const std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> hash(EVP_MD_CTX_new(), EVP_MD_CTX_free);
    if (!file || !hash || EVP_DigestInit_ex(hash.get(), EVP_sha256(), nullptr) != 1) return {};
    std::array<char, 64 * 1024> chunk{};
    for (;;) {
        file.read(chunk.data(), chunk.size());
        if (EVP_DigestUpdate(hash.get(), chunk.data(), file.gcount()) != 1 || file.bad()) return {};
        if (file.eof()) break;
        if (!file) return {};
    }
    std::array<unsigned char, EVP_MAX_MD_SIZE> digest{};
    unsigned size = 0;
    if (EVP_DigestFinal_ex(hash.get(), digest.data(), &size) != 1) return {};
    std::ostringstream identity;
    identity << normalizationVersion << ":sha256:" << std::hex << std::setfill('0');
    for (unsigned i = 0; i < size; ++i) identity << std::setw(2) << static_cast<unsigned>(digest[i]);
    return identity.str();
}

// A downloaded or imported world grid is identified by its name, size and
// content, so its normalized tiles stay valid in a copy of the cache on
// another machine or operating system. The digest is remembered in the cache.
std::string contentGeneration(const fs::path& path, const fs::path& cache, std::stop_token stop) {
    try {
        return std::string(normalizationVersion) + ":sha256:" + fingerprintSources({path}, stop, normalizationVersion, cache);
    } catch (const std::exception&) {
        if (stop.stop_requested()) return {};
        throw;
    }
}

// Detects a replaced grid within this machine. It also keys the derived
// header beside the cache, which a copy elsewhere rebuilds.
std::string rasterGeneration(const fs::path& path) {
    chart::platform::FileInfo status{};
    if (chart::platform::stat(path, &status) != 0 || !S_ISREG(status.st_mode)) return {};
    std::ostringstream identity;
    identity << normalizationVersion << ':' << status.st_dev << ':' << status.st_ino << ':' << status.st_size
             << ':' << status.st_mtim.tv_sec << ':' << status.st_mtim.tv_nsec
             << ':' << status.st_ctim.tv_sec << ':' << status.st_ctim.tv_nsec;
    return identity.str();
}

} // namespace

std::filesystem::path packagedTerrainGrid() {
    std::error_code error;
    const auto executable = chart::platform::executablePath();
    if (executable.is_absolute()) {
        const auto grid = executable.parent_path().parent_path() / "share/bbn-chartplotter/gebco-2026-medium.nc";
        if (fs::is_regular_file(grid, error)) return grid;
    }
#ifdef BBN_TERRAIN_GRID_PATH
    if (fs::is_regular_file(BBN_TERRAIN_GRID_PATH, error)) return BBN_TERRAIN_GRID_PATH;
#endif
#ifdef BBN_BUILD_TERRAIN_GRID_PATH
    if (fs::is_regular_file(BBN_BUILD_TERRAIN_GRID_PATH, error)) return BBN_BUILD_TERRAIN_GRID_PATH;
#endif
    return {};
}

struct WorldTerrainSource::Impl {
    Impl(fs::path directory, fs::path packagedGrid, std::shared_ptr<const ResourceManager> budgets)
        : cache(std::move(directory)), package(std::move(packagedGrid)), resources(std::move(budgets)) {}

    using Clock = std::chrono::steady_clock;

    struct Source {
        fs::path path;
        std::string fileIdentity;
        SharedName generation;
        TerrainTileProvenance attribution;
        double columnSpacing{}, rowSpacing{};
        int columns{}, rows{};
        WorldDatum datum{WorldDatum::unverified};
        bool packaged{}, netCdf{};
        std::vector<std::shared_ptr<const HeightTile>> packagedTiles;
        IdleConnections<WorldElevationRaster, 2> readers;
        std::mutex netCdfMutex;
        std::unique_ptr<WorldElevationRaster> netCdfReader;
        std::atomic<Clock::time_point> retryAfter{};
        std::atomic<unsigned> readFailures{};

        // Medium and smaller grids can supply the entire overview. Bound
        // native read windows for finer grids by using them only at depth.
        bool fits(int zoom) const {
            constexpr double maximumPixelsPerInterval = 12.0;
            const auto spacing = 360.0 / ((1 << zoom) * HeightTile::intervals);
            return (columns <= 5400 && rows <= 2700) ||
                   spacing <= maximumPixelsPerInterval * std::min(columnSpacing, rowSpacing);
        }
    };

    // Derived source headers let warm caches select a world tier before
    // GDAL registers drivers or opens NetCDF/HDF5. There are at most four
    // small records and a raw file identity change invalidates its record.
    fs::path sourceHeaderPath(std::size_t level) const {
        return cache / terrainStoreCacheDirectory / ("world-source-" + std::to_string(level) + ".meta");
    }

    static bool validGeneration(std::string_view generation) {
        const auto prefix = std::string(normalizationVersion) + ":sha256:";
        if (!generation.starts_with(prefix)) return false;
        generation.remove_prefix(prefix.size());
        return isCacheDigest(generation);
    }

    static std::uint64_t headerChecksum(std::string_view text) {
        std::uint64_t checksum = 14695981039346656037ULL;
        for (const unsigned char byte : text) {
            checksum = (checksum ^ byte) * 1099511628211ULL;
        }
        return checksum;
    }

    static bool loadPackagedTiles(Source& source) {
        const auto database = source.path.parent_path() / "gebco-2026-bootstrap.sqlite3";
        std::error_code error;
        if (!fs::is_regular_file(database, error)) return false;
        try {
            auto tiles = readPackagedTerrain(database, source.generation);
            if (tiles.empty()) return false;
            for (auto& tile : tiles) source.packagedTiles.push_back(std::make_shared<HeightTile>(std::move(tile)));
            return true;
        } catch (const std::exception&) {
            source.packagedTiles.clear();
            return false;
        }
    }

    bool readSourceHeader(Source& source, std::size_t level) const {
        if (cache.empty()) return false;
        try {
            const auto bytes = readWholeFile(sourceHeaderPath(level), 512);
            const std::string text(bytes.begin(), bytes.end());
            const auto separator = text.find('\n');
            if (separator == std::string::npos) return false;
            const std::string_view payload(text.data(), separator);
            const auto end = text.data() + text.size();
            std::uint64_t checksum{};
            const auto decoded = std::from_chars(text.data() + separator + 1, end, checksum);
            if (decoded.ec != std::errc{} || decoded.ptr != end || checksum != headerChecksum(payload)) return false;
            std::istringstream stream{std::string(payload)};
            std::string identity, generation;
            int columns{}, rows{}, datum{}, netCdf{};
            double columnSpacing{}, rowSpacing{};
            if (!(stream >> identity >> generation >> columns >> rows >> columnSpacing >> rowSpacing >> datum >> netCdf) ||
                identity != source.fileIdentity ||
                (!source.generation.empty() && generation != source.generation) ||
                (source.generation.empty() && !validGeneration(generation)) ||
                columns < 4 || columns > 172800 || rows < 2 || rows > 86400 ||
                !std::isfinite(columnSpacing) || !std::isfinite(rowSpacing) ||
                columnSpacing <= 0 || std::abs(columnSpacing * columns - 360) > columnSpacing * 0.01 ||
                rowSpacing <= 0 || std::abs(rowSpacing * rows - 180) > rowSpacing * 2 ||
                datum < 0 || datum > static_cast<int>(WorldDatum::egm2008) || netCdf < 0 || netCdf > 1) return false;
            source.generation = std::move(generation);
            source.columns = columns;
            source.rows = rows;
            source.columnSpacing = columnSpacing;
            source.rowSpacing = rowSpacing;
            source.datum = static_cast<WorldDatum>(datum);
            source.netCdf = netCdf != 0;
            return true;
        } catch (const std::exception&) {
            return false;
        }
    }

    void writeSourceHeader(const Source& source, std::size_t level) const {
        if (cache.empty()) return;
        std::ostringstream stream;
        stream << source.fileIdentity << ' ' << source.generation << ' ' << source.columns << ' ' << source.rows
               << ' ' << std::setprecision(std::numeric_limits<double>::max_digits10)
               << source.columnSpacing << ' ' << source.rowSpacing << ' ' << static_cast<int>(source.datum)
               << ' ' << source.netCdf;
        auto text = stream.str();
        const auto checksum = headerChecksum(text);
        text += '\n' + std::to_string(checksum);
        const auto bytes = std::span(reinterpret_cast<const std::uint8_t*>(text.data()), text.size());
        try {
            publishFile(sourceHeaderPath(level), {bytes});
        } catch (const std::exception&) {
            // Raw source discovery still works when metadata cannot be saved.
        }
    }

    using SourceSet = std::array<std::shared_ptr<Source>, 4>;
    struct Inventory {
        std::uint64_t revision{};
        SourceSet sources;
        std::array<std::string, maximumTerrainZoom + 1> certificateGenerations;
    };

    struct PublishedCertificates {
        std::shared_ptr<const Inventory> catalog;
        std::shared_ptr<const TerrainErrorCertificates> metadata;
    };

    static constexpr auto probeInterval = std::chrono::seconds(2);

    std::shared_ptr<const Inventory> refresh(bool force, std::stop_token stop) {
        auto previous = inventory.load();
        const auto now = Clock::now();
        if (stop.stop_requested()) return previous;
        if (!force && previous && now < nextProbe.load()) return previous;

        const terrain_trace::Scope discovery("world_source_discovery");
        std::unique_lock lock(refreshMutex, std::defer_lock);
        if (!previous) lock.lock();
        else if (!lock.try_lock()) return previous;
        previous = inventory.load();
        if (!force && previous && now < nextProbe.load()) return previous;
        const auto directory = cache / worldReliefCacheDirectory;
        const std::array choices{
            cache.empty() ? fs::path{} : directory / "full.grid",
            cache.empty() ? fs::path{} : directory / "medium.grid",
            cache.empty() ? fs::path{} : directory / "coarse.grid",
            package.empty() ? packagedTerrainGrid() : package,
        };
        SourceSet sources;
        bool retrying = false;
        for (std::size_t i = 0; i < choices.size(); ++i) {
            if (stop.stop_requested()) return previous;
            const auto& path = choices[i];
            if (path.empty()) continue;
            auto identity = rasterGeneration(path);
            if (identity.empty()) continue;
            auto current = previous ? previous->sources[i] : nullptr;
            if (current && current->fileIdentity == identity && current->path == path) {
                auto retry = current->retryAfter.load();
                if (retry != Clock::time_point{} && now >= retry &&
                    current->retryAfter.compare_exchange_strong(retry, Clock::time_point{})) retrying = true;
                sources[i] = std::move(current);
                continue;
            }
            try {
                const bool packaged = i + 1 == choices.size();
                const bool usePackagedDigest = packaged && package.empty();
                auto source = std::make_shared<Source>();
                source->path = path;
                source->fileIdentity = identity;
                source->packaged = packaged;
                const bool cachedHeader = readSourceHeader(*source, i);
                if (!cachedHeader) {
                    source->generation = usePackagedDigest ? packagedGeneration(path) : contentGeneration(path, cache, stop);
                } else if (!usePackagedDigest) {
                    // A grid read just after it was written has no record for
                    // copies of the cache yet. Its remembered digest records
                    // one once the grid is settled, without reading it again.
                    try {
                        static_cast<void>(contentGeneration(path, cache, stop));
                    } catch (const std::exception&) {
                    }
                }
                if (source->generation.empty()) continue;
                const bool bundled = usePackagedDigest && loadPackagedTiles(*source);
                if (!cachedHeader) {
                    if (bundled) {
                        // The asset contains the canonical tiles of the 4′
                        // GEBCO package with the matching raw file digest.
                        source->columns = 5400;
                        source->rows = 2700;
                        source->columnSpacing = source->rowSpacing = 360.0 / source->columns;
                        source->datum = WorldDatum::gebco;
                        source->netCdf = true;
                    } else {
                        const CPLErrorHandlerPusher quiet(CPLQuietErrorHandler);
                        auto raster = std::make_unique<WorldElevationRaster>(path);
                        source->columns = raster->columns;
                        source->rows = raster->rows;
                        source->columnSpacing = raster->projection[1];
                        source->rowSpacing = -raster->projection[5];
                        source->datum = referenceDatum(*raster, usePackagedDigest);
                        source->netCdf = std::string_view(raster->data->GetDriverName()) == "netCDF";
                        if (source->netCdf) source->netCdfReader = std::move(raster);
                        else source->readers.give(std::move(raster));
                    }
                }
                if (rasterGeneration(path) != identity) {
                    sources[i] = std::move(current);
                    continue;
                }
                if (!cachedHeader) writeSourceHeader(*source, i);
                source->attribution = provenance(source->datum, std::max(source->columnSpacing, source->rowSpacing));
                sources[i] = std::move(source);
                failedIdentity[i].clear();
            } catch (const std::exception& error) {
                if (failedIdentity[i] != identity) {
                    std::clog << "Terrain grid " << path << ": " << error.what() << '\n';
                    failedIdentity[i] = std::move(identity);
                }
                // A bad candidate cannot replace the last published catalog
                // entry. Its already-normalized tiles remain usable and the
                // candidate can be probed again after a transient failure.
                sources[i] = std::move(current);
            }
        }
        if (stop.stop_requested()) return previous;
        nextProbe.store(now + probeInterval);
        if (!retrying && previous && sources == previous->sources) return previous;
        auto updated = std::make_shared<Inventory>(Inventory{
            .revision = previous ? previous->revision + 1 : 1,
            .sources = std::move(sources),
            .certificateGenerations = {},
        });
        const Source* parentSource{};
        for (int zoom = 0; zoom <= maximumTerrainZoom; ++zoom) {
            const Source* preferred{};
            for (const auto& source : updated->sources) {
                if (source && source->fits(zoom) &&
                    (!preferred || source->attribution.resolutionMetres < preferred->attribution.resolutionMetres)) {
                    preferred = source.get();
                }
            }
            // Never skip a level when the independently normalized child
            // can use a different, higher-priority source than its parent.
            if (preferred && preferred == parentSource) updated->certificateGenerations[zoom] = preferred->generation;
            parentSource = preferred;
        }
        float best = -1.0F;
        for (const auto& source : updated->sources) {
            if (source && (best < 0 || source->attribution.resolutionMetres < best)) {
                best = source->attribution.resolutionMetres;
            }
        }
        inventory.store(updated);
        availableResolution.store(best);
        publishedRevision.store(updated->revision);
        return updated;
    }

    std::unique_ptr<TerrainStore> takeStore() {
        if (cache.empty()) return {};
        if (auto store = stores.take()) return store;
        if (Clock::now() < nextStoreRetry.load()) return {};
        try {
            const auto directory = cache / terrainStoreCacheDirectory;
            fs::create_directories(directory);
            return std::make_unique<TerrainStore>(directory / normalizedTerrainDatabaseName);
        } catch (const std::exception& error) {
            const auto retry = Clock::now() + probeInterval;
            if (nextStoreRetry.exchange(retry) < retry - probeInterval) {
                std::clog << "Terrain store: " << error.what() << '\n';
            }
            return {};
        }
    }

    std::shared_ptr<const TerrainErrorCertificates> errorCertificates() const {
        const auto catalog = inventory.load();
        const auto snapshot = certificates.load();
        if (!snapshot || snapshot->catalog != catalog || snapshot->metadata->edges.empty()) return {};
        if (std::ranges::any_of(catalog->sources, [](const auto& source) {
            return source && source->retryAfter.load() != Clock::time_point{};
        })) return {};
        return snapshot->metadata;
    }

    void recordErrorCertificate(const HeightTile& child, const TerrainSurfaceApproximation& error) {
        if (cache.empty() || !validTerrainTileId(child.id) || child.id.zoom == 0 || child.contributions.size() != 1) return;
        const auto catalog = inventory.load();
        const auto& contributor = child.contributions.front();
        if (!catalog || contributor.generation != catalog->certificateGenerations[child.id.zoom]) return;
        const auto published = certificates.load();
        if (published && published->catalog == catalog && published->metadata->edges.contains(child.id)) return;
        const std::lock_guard lock(certificateMutex);
        if (pendingCertificates.size() >= 1024) return;
        pendingCertificates.try_emplace(child.id, TerrainCertificateEntry{contributor.generation.text(), child.id, error});
    }

    void refreshCertificates(const std::shared_ptr<const Inventory>& catalog, std::stop_token stop) {
        if (cache.empty() || !catalog || stop.stop_requested()) return;
        std::vector<TerrainCertificateEntry> entries;
        {
            const std::lock_guard lock(certificateMutex);
            for (auto& [id, entry] : pendingCertificates) {
                if (entry.generation == catalog->certificateGenerations[id.zoom]) entries.push_back(std::move(entry));
            }
            pendingCertificates.clear();
        }
        const auto published = certificates.load();
        if (entries.empty() && published && published->catalog == catalog) return;
        if (entries.empty()) {
            std::error_code error;
            const auto path = cache / terrainStoreCacheDirectory / normalizedTerrainDatabaseName;
            if (!fs::is_regular_file(path, error)) return;
        }
        auto store = takeStore();
        if (!store) return;
        try {
            const terrain_trace::Scope trace("terrain_certificate_cache_refresh");
            if (store->writeCertificates(entries) && !stop.stop_requested()) {
                auto snapshot = std::make_shared<TerrainErrorCertificates>();
                snapshot->generations = catalog->certificateGenerations;
                store->readCertificates(*snapshot);
                if (inventory.load() == catalog && !stop.stop_requested()) {
                    certificates.store(std::make_shared<PublishedCertificates>(PublishedCertificates{
                        catalog, std::move(snapshot),
                    }));
                }
            }
        } catch (const std::exception& error) {
            std::clog << "Terrain error certificates: " << error.what() << '\n';
        }
        stores.give(std::move(store));
    }

    struct CacheWrite {
        std::string generation;
        std::shared_ptr<const HeightTile> tile;
        TerrainCacheWrite retention;
    };
    static constexpr std::size_t maximumWriteBatch = 32;

    void publishTile(TerrainStore& store, CacheWrite write, std::stop_token stop) {
        {
            std::unique_lock lock(writeMutex);
            const auto space = [&] { return pendingWrites.size() < maximumWriteBatch; };
            if (!space() && write.retention.prepared) {
                const auto waiting = terrain_trace::now();
                const auto available = writeChanged.wait(lock, stop, space);
                terrain_trace::duration("world_cache_backpressure_wait", waiting, write.tile->id);
                if (!available) return;
            } else if (!space()) {
                terrain_trace::instant("world_cache_interactive_write_skipped", write.tile->id);
                return;
            }
            if (stop.stop_requested()) return;
            const bool prepared = write.retention.prepared;
            pendingWrites.push_back(std::move(write));
            if (writerActive || (prepared && pendingWrites.size() < 16)) return;
            writerActive = true;
        }
        writePending(store);
    }

    void flushPrepared(std::stop_token stop) {
        {
            std::unique_lock lock(writeMutex);
            if (!writeChanged.wait(lock, stop, [&] { return !writerActive; }) ||
                stop.stop_requested() || pendingWrites.empty()) return;
            writerActive = true;
        }
        if (auto store = takeStore()) {
            writePending(*store);
            stores.give(std::move(store));
        } else {
            const std::lock_guard lock(writeMutex);
            writerActive = false;
            writeChanged.notify_all();
        }
    }

    void writePending(TerrainStore& store) {
        std::vector<CacheWrite> batch;
        for (;;) {
            {
                const std::lock_guard lock(writeMutex);
                if (pendingWrites.empty()) {
                    writerActive = false;
                    writeChanged.notify_all();
                    return;
                }
                batch.swap(pendingWrites);
                writeChanged.notify_all();
            }
            try {
                std::vector<TerrainCacheEntry> entries;
                entries.reserve(batch.size());
                for (const auto& item : batch) entries.push_back({item.generation, *item.tile, item.retention});
                const auto admitted = store.writeBatch(entries);
                if (admitted < entries.size()) {
                    terrain_trace::instant("world_cache_publication_skipped", {}, entries.size() - admitted);
                }
            } catch (const std::exception& error) {
                std::clog << "Write normalized terrain: " << error.what() << '\n';
            }
            batch.clear();
        }
    }

    std::shared_ptr<const HeightTile> readTile(Source& source, std::unique_ptr<TerrainStore>& store, TerrainTileId id,
                                               std::stop_token stop, bool prepared, bool cacheTile) {
        if (id.zoom <= 1 && !source.packagedTiles.empty()) {
            return source.packagedTiles[id.zoom == 0 ? 0 : 1 + id.x + 2 * id.y];
        }
        if (cacheTile && !store) store = takeStore();
        if (store) {
            try {
                if (auto cached = store->read(id, source.generation); cached && !stop.stop_requested()) {
                    return std::make_shared<HeightTile>(std::move(*cached));
                }
            } catch (const std::exception& error) {
                std::clog << "Read normalized terrain: " << error.what() << '\n';
            }
        }
        if (stop.stop_requested() || Clock::now() < source.retryAfter.load() ||
            rasterGeneration(source.path) != source.fileIdentity) return {};
        const auto started = Clock::now();
        const auto open = [&]() -> std::unique_ptr<WorldElevationRaster> {
            if (stop.stop_requested() || rasterGeneration(source.path) != source.fileIdentity) return {};
            const CPLErrorHandlerPusher quiet(CPLQuietErrorHandler);
            const terrain_trace::Scope opening("world_raster_open_for_tile", id);
            auto reader = std::make_unique<WorldElevationRaster>(source.path);
            if (rasterGeneration(source.path) != source.fileIdentity) return {};
            return reader;
        };
        std::unique_ptr<WorldElevationRaster> reader;
        WorldElevationRaster* raster = nullptr;
        if (source.netCdf) {
            // NetCDF/HDF5 already serialize dataset I/O. Share decoded GDAL
            // blocks and release the lock before the CPU filter runs.
            const auto waiting = terrain_trace::now();
            const std::lock_guard lock(source.netCdfMutex);
            terrain_trace::duration("world_raster_lock_wait", waiting, id);
            if (!source.netCdfReader) source.netCdfReader = open();
            raster = source.netCdfReader.get();
        } else {
            reader = source.readers.take();
            if (!reader) reader = open();
            raster = reader.get();
        }
        if (!raster) return {};
        auto tile = normalize(*raster, id, source.attribution, source.generation, resources.get(),
                              source.netCdf && !raster->canReadConcurrently() ? &source.netCdfMutex : nullptr, stop);
        if (!tile || stop.stop_requested() || rasterGeneration(source.path) != source.fileIdentity) return {};
        source.readFailures.store(0);
        source.retryAfter.store(Clock::time_point{});
        if (reader && (!resources || !resources->snapshot().pressured())) source.readers.give(std::move(reader));
        if (store) {
            try {
                const auto milliseconds = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - started);
                publishTile(*store, {
                    .generation = source.generation,
                    .tile = tile,
                    .retention = {
                        .reconstructionMilliseconds = static_cast<std::uint32_t>(
                            std::min(milliseconds.count(), std::int64_t{60'000})),
                        .prepared = prepared,
                        .protectFallback = source.packaged && id.zoom <= 1 && coversTile(*tile),
                    },
                }, stop);
            } catch (const std::exception& error) {
                std::clog << "Write normalized terrain: " << error.what() << '\n';
            }
        }
        return tile;
    }

    std::shared_ptr<const HeightTile> compose(const SourceSet& sources, std::unique_ptr<TerrainStore>& store,
                                              TerrainTileId id, std::stop_token stop, bool prepared, bool cacheTile) {
        std::array<Source*, std::tuple_size_v<SourceSet>> candidates{};
        auto end = candidates.begin();
        for (const auto& source : sources) {
            if (source && source->fits(id.zoom)) *end++ = source.get();
        }
        // Stable ties keep the explicit installed-level precedence.
        std::stable_sort(candidates.begin(), end, [](const auto* left, const auto* right) {
            return left->attribution.resolutionMetres < right->attribution.resolutionMetres;
        });

        std::shared_ptr<HeightTile> composed;
        std::shared_ptr<const HeightTile> completeFallback;
        for (auto it = candidates.begin(); it != end && !stop.stop_requested(); ++it) {
            auto& source = **it;
            const bool compatible = composed && compatibleDatum(composed->provenance, source.attribution);
            if (composed && !compatible && completeFallback) continue;
            std::shared_ptr<const HeightTile> input;
            try {
                input = readTile(source, store, id, stop, prepared, cacheTile);
            } catch (const ResourcePressure&) {
                throw;
            } catch (const std::exception& error) {
                const auto failures = source.readFailures.fetch_add(1);
                const auto delay = std::chrono::seconds(1U << std::min(failures, 5U));
                source.retryAfter.store(Clock::now() + delay);
                if (failures == 0) std::clog << "Read terrain grid " << source.path << ": " << error.what() << '\n';
                continue;
            }
            if (!input || input->contributions.empty()) continue;
            if (compatible) {
                mergeSamples(*composed, *input);
                if (coversTile(*composed)) {
                    includeCompositionError(*composed);
                    return composed;
                }
            } else if (coversTile(*input)) {
                if (!composed) return input;
                completeFallback = std::move(input);
            } else if (!composed && (source.attribution.source == "GEBCO" ||
                                     source.attribution.datumStatus == TerrainDatumStatus::native)) {
                composed = std::make_shared<HeightTile>(*input);
            }
        }
        if (completeFallback) return completeFallback;
        if (composed) includeCompositionError(*composed);
        return composed;
    }

    std::shared_ptr<const HeightTile> load(TerrainTileId id, std::stop_token stop, bool prepared, bool cacheTile) {
        if (!validTerrainTileId(id) || stop.stop_requested()) return {};
        const auto selected = refresh(false, stop);
        if (!selected || stop.stop_requested()) return {};
        std::unique_ptr<TerrainStore> store;
        const terrain_trace::Scope composition("world_source_composition", id);
        auto tile = compose(selected->sources, store, id, stop, prepared, cacheTile);
        stores.give(std::move(store));
        if (stop.stop_requested() || inventory.load() != selected) return {};
        return tile;
    }

    std::shared_ptr<const HeightTile> loadPackagedRoot(std::stop_token stop) {
        if (!package.empty() || stop.stop_requested()) return {};
        Source packaged;
        packaged.path = packagedTerrainGrid();
        packaged.fileIdentity = rasterGeneration(packaged.path);
        if (packaged.fileIdentity.empty()) return {};
        if (!readSourceHeader(packaged, std::tuple_size_v<SourceSet> - 1)) {
            packaged.generation = packagedGeneration(packaged.path);
        }
        if (packaged.generation.empty() || !loadPackagedTiles(packaged) ||
            stop.stop_requested() || rasterGeneration(packaged.path) != packaged.fileIdentity) return {};
        const auto root = std::ranges::find(packaged.packagedTiles, TerrainTileId{}, &HeightTile::id);
        return root == packaged.packagedTiles.end() ? nullptr : *root;
    }

    fs::path cache;
    fs::path package;
    std::shared_ptr<const ResourceManager> resources;
    std::mutex refreshMutex;
    std::array<std::string, std::tuple_size_v<SourceSet>> failedIdentity;
    std::atomic<Clock::time_point> nextProbe{}, nextStoreRetry{};
    std::atomic<std::shared_ptr<const Inventory>> inventory;
    std::atomic<std::shared_ptr<const PublishedCertificates>> certificates;
    std::atomic<std::uint64_t> publishedRevision{};
    std::atomic<float> availableResolution{-1.0F};
    IdleConnections<TerrainStore, 4> stores;
    std::mutex certificateMutex;
    std::map<TerrainTileId, TerrainCertificateEntry> pendingCertificates;
    std::mutex writeMutex;
    std::condition_variable_any writeChanged;
    std::vector<CacheWrite> pendingWrites;
    bool writerActive{};
};

WorldTerrainSource::WorldTerrainSource(fs::path cache, fs::path package,
                                       std::shared_ptr<const ResourceManager> resources)
    : impl_(std::make_unique<Impl>(std::move(cache), std::move(package), std::move(resources))) {}

WorldTerrainSource::~WorldTerrainSource() = default;

std::uint64_t WorldTerrainSource::revision() const noexcept {
    return impl_->publishedRevision.load();
}

float WorldTerrainSource::availableResolutionMetres() const noexcept {
    return impl_->availableResolution.load();
}

std::uint64_t WorldTerrainSource::refresh(std::stop_token stop) {
    if (const auto catalog = impl_->refresh(true, stop)) {
        impl_->refreshCertificates(catalog, stop);
        return catalog->revision;
    }
    return 0;
}

std::shared_ptr<const HeightTile> WorldTerrainSource::loadPackagedRoot(std::stop_token stop) {
    return impl_->loadPackagedRoot(stop);
}

std::shared_ptr<const HeightTile> WorldTerrainSource::load(TerrainTileId id, std::stop_token stop, bool prepared) {
    return impl_->load(id, stop, prepared, true);
}

std::shared_ptr<const HeightTile> WorldTerrainSource::loadForExport(TerrainTileId id) {
    return impl_->load(id, {}, false, false);
}

std::shared_ptr<const TerrainErrorCertificates> WorldTerrainSource::errorCertificates() const {
    return impl_->errorCertificates();
}

void WorldTerrainSource::recordErrorCertificate(const HeightTile& child, const TerrainSurfaceApproximation& error) {
    impl_->recordErrorCertificate(child, error);
}

void WorldTerrainSource::flushPrepared(std::stop_token stop) {
    impl_->flushPrepared(stop);
    impl_->refreshCertificates(impl_->inventory.load(), stop);
}

} // namespace chart
