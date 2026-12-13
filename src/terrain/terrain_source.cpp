/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "terrain/terrain_source.hpp"

#include "relief/world_relief.hpp"
#include "scheduler/resource_manager.hpp"
#include "terrain/terrain_store.hpp"
#include "terrain/world_elevation_raster.hpp"

#include <cpl_error.h>
#include <openssl/evp.h>

#include <algorithm>
#include <cmath>
#include <fstream>
#include <iomanip>
#include <iostream>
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
constexpr std::string_view normalizationVersion = "world-heightfield-v1";

struct Sample {
    int knot;
    double fraction;
};

using Coordinates = std::array<Sample, samplingSide>;
using SampleGrid = std::array<std::int16_t, samplingSide * samplingSide>;

Sample sampleAt(double coordinate) {
    const auto knot = static_cast<int>(std::floor(coordinate));
    return {knot, coordinate - knot};
}

Coordinates longitudeSamples(TerrainTileId id, const WorldElevationRaster& raster) {
    const int count = (1 << id.zoom) * samplingIntervals;
    Coordinates result{};
    for (int i = 0; i < samplingSide; ++i) {
        const int unwrapped = id.x * samplingIntervals + i - samplingHalo;
        const int canonical = modulo(unwrapped, count);
        const auto longitude = 360.0 * canonical / count - 180.0;
        auto sample = sampleAt(raster.column(longitude));
        // Keep the read window contiguous without changing the interpolation
        // weights across the antimeridian.
        sample.knot += ((unwrapped - canonical) / count) * raster.columns;
        result[i] = sample;
    }
    return result;
}

Coordinates latitudeSamples(TerrainTileId id, const WorldElevationRaster& raster) {
    const int count = (1 << id.zoom) * samplingIntervals;
    constexpr double pi = std::numbers::pi;
    Coordinates result{};
    for (int i = 0; i < samplingSide; ++i) {
        const int y = std::clamp(id.y * samplingIntervals + i - samplingHalo, 0, count);
        const auto mercator = pi * (1.0 - 2.0 * y / count);
        const auto latitude = std::atan(std::sinh(mercator)) * (180.0 / pi);
        result[i] = sampleAt(raster.row(latitude));
    }
    return result;
}

std::int16_t interpolate(const WorldElevationRaster& raster, const float* top, const float* bottom,
                         Sample x, Sample y) {
    const std::array heights{top[x.knot], top[x.knot + 1], bottom[x.knot], bottom[x.knot + 1]};
    const std::array weights{(1 - x.fraction) * (1 - y.fraction), x.fraction * (1 - y.fraction),
                             (1 - x.fraction) * y.fraction, x.fraction * y.fraction};
    double weightedHeight = 0;
    double totalWeight = 0;
    for (std::size_t i = 0; i < heights.size(); ++i) {
        if (!raster.valid(heights[i])) continue;
        weightedHeight += heights[i] * weights[i];
        totalWeight += weights[i];
    }
    if (totalWeight < 0.999999) return HeightTile::noData;
    return static_cast<std::int16_t>(std::lround(weightedHeight / totalWeight));
}

std::optional<SampleGrid> sampleTile(const WorldElevationRaster& raster, TerrainTileId id,
                                     const ResourceManager* resources, std::stop_token stop) {
    const auto x = longitudeSamples(id, raster);
    const auto y = latitudeSamples(id, raster);
    const auto west = x.front().knot;
    const auto width = x.back().knot - west + 2;
    const auto north = y.front().knot;
    const auto south = std::min(y.back().knot + 1, raster.rows - 1);
    const auto height = south - north + 1;
    constexpr std::size_t maximumBlockSamples = 1'100'000;
    const auto samplesInBlock = static_cast<std::size_t>(width) * height;
    bool wholeBlock = samplesInBlock <= maximumBlockSamples;
    std::optional<ResourceReservation> reservation;
    if (resources) {
        const auto reserve = [&](std::size_t samples) {
            return resources->tryReserve(ResourceKind::elevation,
                sizeof(SampleGrid) + samples * (sizeof(float) + sizeof(std::uint8_t)));
        };
        if (wholeBlock) reservation = reserve(samplesInBlock);
        if (!reservation) {
            wholeBlock = false;
            reservation = reserve(static_cast<std::size_t>(width) * 2);
        }
        if (!reservation) throw ResourcePressure("Terrain normalization working memory");
    }
    std::vector<float> values(wholeBlock ? samplesInBlock : static_cast<std::size_t>(width) * 2);
    if (wholeBlock) raster.read(west, north, width, height, values.data(), width);

    SampleGrid result{};
    int lastRow = -1;
    for (int j = 0; j < samplingSide; ++j) {
        if (stop.stop_requested()) return {};
        const auto row = y[j].knot;
        const auto nextRow = std::min(row + 1, raster.rows - 1);
        const float* top;
        const float* bottom;
        if (wholeBlock) {
            top = values.data() + static_cast<std::size_t>(row - north) * width;
            bottom = values.data() + static_cast<std::size_t>(nextRow - north) * width;
        } else {
            if (row != lastRow) {
                raster.read(west, row, width, nextRow - row + 1, values.data(), width);
                lastRow = row;
            }
            top = values.data();
            bottom = top + (nextRow - row) * width;
        }
        for (int i = 0; i < samplingSide; ++i) {
            result[j * samplingSide + i] = interpolate(raster, top, bottom, {x[i].knot - west, x[i].fraction}, y[j]);
        }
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

TerrainTileProvenance provenance(const WorldElevationRaster& raster, bool packaged) {
    const auto* doi = raster.data->GetMetadataItem("NC_GLOBAL#identifier_product_doi");
    const bool gebco = packaged || (doi && std::string_view(doi).find("4f68d5c7-45eb-f999-e063-7086abc036fa") != std::string_view::npos);
    return TerrainTileProvenance{
        .source = gebco ? "GEBCO" : "Imported worldwide grid",
        .version = gebco ? "2026" : "",
        .datum = gebco ? "Approximate mean sea level" : "Unverified source datum",
        .resolutionMetres = static_cast<float>(std::max(raster.projection[1], -raster.projection[5]) * metersPerDegree),
        .datumStatus = TerrainDatumStatus::approximate,
    };
}

std::shared_ptr<const HeightTile> normalize(const WorldElevationRaster& raster, TerrainTileId id,
                                            const TerrainTileProvenance& source, const ResourceManager* resources,
                                            std::stop_token stop) {
    const auto samples = sampleTile(raster, id, resources, stop);
    if (!samples) return {};
    auto tile = std::make_shared<HeightTile>();
    tile->id = id;
    for (int y = 0; y < HeightTile::side; ++y) {
        for (int x = 0; x < HeightTile::side; ++x) {
            const auto value = (*samples)[2 * y * samplingSide + 2 * x];
            const int index = y * HeightTile::side + x;
            tile->elevations[index] = value;
            if (value != HeightTile::noData) {
                tile->classification[index] = value > 0 ? TerrainSurface::land : TerrainSurface::water;
            }
        }
    }
    tile->maximumError = geometricError(*samples);
    tile->provenance = source;
    return tile;
}

bool coversTile(const HeightTile& tile) {
    for (int y = 0; y <= HeightTile::intervals; ++y) {
        for (int x = 0; x <= HeightTile::intervals; ++x) {
            if (tile.elevations[HeightTile::sampleIndex(x, y)] == HeightTile::noData) return false;
        }
    }
    return true;
}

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

std::string rasterGeneration(const fs::path& path) {
    struct stat status{};
    if (::stat(path.c_str(), &status) != 0 || !S_ISREG(status.st_mode)) return {};
    std::ostringstream identity;
    identity << normalizationVersion << ':' << status.st_dev << ':' << status.st_ino << ':' << status.st_size
             << ':' << status.st_mtim.tv_sec << ':' << status.st_mtim.tv_nsec
             << ':' << status.st_ctim.tv_sec << ':' << status.st_ctim.tv_nsec;
    return identity.str();
}

} // namespace

std::filesystem::path packagedTerrainGrid() {
    std::error_code error;
    const auto executable = fs::read_symlink("/proc/self/exe", error);
    if (!error && executable.is_absolute()) {
        const auto grid = executable.parent_path().parent_path() / "share/bbn-chartplotter/gebco-2026-coarse.nc";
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

    struct Source {
        fs::path path;
        std::string fileIdentity;
        std::string generation;
        bool bundled{};
        std::unique_ptr<WorldElevationRaster> raster;
        TerrainTileProvenance attribution;
    };

    std::shared_ptr<const HeightTile> load(TerrainTileId id, std::stop_token stop) {
        if (!validTerrainTileId(id) || stop.stop_requested()) return {};
        const std::lock_guard lock(mutex);
        if (stop.stop_requested()) return {};
        if (!storeAttempted) openStore();
        if (canonical) return readTile(*canonical, id, stop);
        if (sourceUnavailable) return {};

        const auto directory = cache / worldReliefCacheDirectory;
        const std::array choices{
            cache.empty() ? fs::path{} : directory / "full.grid",
            cache.empty() ? fs::path{} : directory / "medium.grid",
            cache.empty() ? fs::path{} : directory / "coarse.grid",
            package.empty() ? packagedTerrainGrid() : package,
        };
        for (std::size_t i = 0; i < choices.size(); ++i) {
            const auto& path = choices[i];
            if (stop.stop_requested()) return {};
            if (path.empty()) continue;
            const bool bundled = i == choices.size() - 1 && package.empty();
            auto fileIdentity = rasterGeneration(path);
            if (fileIdentity.empty()) continue;
            auto generation = bundled ? packagedGeneration(path) : fileIdentity;
            if (generation.empty()) continue;

            try {
                Source source{.path = path, .fileIdentity = std::move(fileIdentity),
                    .generation = std::move(generation), .bundled = bundled, .raster = {}, .attribution = {}};
                // Choose one canonical source with root coverage. A cached
                // root is proof of coverage for the same source generation.
                if (auto root = readTile(source, {}, stop); root && !stop.stop_requested() &&
                    rasterGeneration(path) == source.fileIdentity) {
                    canonical = std::make_unique<Source>(std::move(source));
                    return id.zoom == 0 ? std::move(root) : readTile(*canonical, id, stop);
                }
            } catch (const ResourcePressure&) {
                throw;
            } catch (const std::exception& error) {
                std::clog << "Terrain grid " << path << ": " << error.what() << '\n';
            }
        }
        sourceUnavailable = !stop.stop_requested();
        return {};
    }

    void openStore() {
        storeAttempted = true;
        if (cache.empty()) return;
        try {
            const auto directory = cache / terrainStoreCacheDirectory;
            fs::create_directories(directory);
            store = std::make_unique<TerrainStore>(directory / normalizedTerrainDatabaseName);
        } catch (const std::exception& error) {
            std::clog << "Terrain store: " << error.what() << '\n';
        }
    }

    std::shared_ptr<const HeightTile> readTile(Source& source, TerrainTileId id, std::stop_token stop) {
        if (store) {
            try {
                if (auto cached = store->read(id, source.generation); cached && coversTile(*cached) &&
                    !stop.stop_requested()) {
                    return std::make_shared<HeightTile>(std::move(*cached));
                }
            } catch (const std::exception& error) {
                disableStore(error);
            }
        }

        // A source can be replaced after its cached root was published but
        // before a descendant requires its first raster read. Keep the
        // cached generation available and refuse to mix in the replacement.
        if (stop.stop_requested() || rasterGeneration(source.path) != source.fileIdentity) return {};
        if (!source.raster) {
            const CPLErrorHandlerPusher quiet(CPLQuietErrorHandler);
            auto raster = std::make_unique<WorldElevationRaster>(source.path);
            if (rasterGeneration(source.path) != source.fileIdentity) return {};
            source.attribution = provenance(*raster, source.bundled);
            source.raster = std::move(raster);
        }

        auto tile = normalize(*source.raster, id, source.attribution, resources.get(), stop);
        if (!tile || !coversTile(*tile) || stop.stop_requested() ||
            rasterGeneration(source.path) != source.fileIdentity) return {};
        if (store) {
            try {
                (void)store->write(source.generation, *tile);
            } catch (const std::exception& error) {
                disableStore(error);
            }
        }
        return tile;
    }

    void disableStore(const std::exception& error) {
        std::clog << "Terrain store: " << error.what() << '\n';
        store.reset();
    }

    fs::path cache;
    fs::path package;
    std::shared_ptr<const ResourceManager> resources;
    std::mutex mutex;
    bool storeAttempted{};
    bool sourceUnavailable{};
    std::unique_ptr<TerrainStore> store;
    std::unique_ptr<Source> canonical;
};

WorldTerrainSource::WorldTerrainSource(fs::path cache, fs::path package,
                                       std::shared_ptr<const ResourceManager> resources)
    : impl_(std::make_unique<Impl>(std::move(cache), std::move(package), std::move(resources))) {}

WorldTerrainSource::~WorldTerrainSource() = default;

std::shared_ptr<const HeightTile> WorldTerrainSource::load(TerrainTileId id, std::stop_token stop) {
    return impl_->load(id, stop);
}

} // namespace chart
