/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "relief/world_relief.hpp"

#include "downloader/downloads.hpp"
#include "downloader/http_fetch.hpp"
#include "relief/gebco_grid.hpp"
#include "terrain/terrain_source.hpp"
#include "terrain/world_elevation_raster.hpp"
#include "cache/cache_file.hpp"
#include "cache/cache_lock.hpp"

#include <algorithm>
#include <array>
#include <iostream>
#include <stdexcept>
#include <thread>

namespace chart {
namespace {

namespace fs = std::filesystem;
using Resolution = WorldReliefResolution;
using Raster = terrain::WorldElevationRaster;

enum class ExistingGrid { reuse, verify, refresh };

constexpr std::array resolutions{Resolution::coarse, Resolution::medium, Resolution::full};
constexpr std::uint64_t threeGiB = 3ULL * 1024 * 1024 * 1024;
constexpr std::uint64_t fullLimit = 8ULL * 1024 * 1024 * 1024;
constexpr std::uint64_t gebcoNativeBytes = 7466018396ULL;
constexpr int gebcoNativeColumns = 86400;

fs::path gridPath(const fs::path& cache, Resolution resolution) {
    return cache / worldReliefCacheDirectory / (std::string(worldReliefResolutionName(resolution)) + ".grid");
}

fs::path downloadPart(const fs::path& destination) {
    auto part = destination;
    part += ".part";
    return part;
}

fs::path nativeDownloadPath(const fs::path& destination) {
    auto incoming = destination;
    incoming += ".download.nc";
    return incoming;
}

fs::path rejectedNativeDownloadPath(const fs::path& destination) {
    auto rejected = destination;
    rejected += ".download.invalid.nc";
    return rejected;
}

std::uint64_t regularFileBytes(const fs::path& file) {
    std::error_code error;
    if (!fs::is_regular_file(fs::symlink_status(file, error))) return 0;
    const auto bytes = fs::file_size(file, error);
    return error ? 0 : bytes;
}

void checkSpace(const fs::path& directory, std::uint64_t bytes) {
    if (fs::space(directory).available < bytes) throw std::runtime_error("Insufficient disk space for world relief");
}

Raster openWorldDownload(const fs::path& path, int columns, bool native) {
    if (native && regularFileBytes(path) != gebcoNativeBytes) {
        throw std::runtime_error("Incomplete native GEBCO 2026 download");
    }
    Raster raster(path);
    if (raster.columns != columns || raster.rows != columns / 2) {
        throw std::runtime_error("Unexpected dimensions in the GEBCO 2026 world grid");
    }
    return raster;
}

void installNativeWorld(const fs::path& destination, bool refresh, const DownloadProgress& progress,
                        std::stop_token stop) {
    const auto incoming = nativeDownloadPath(destination);
    const auto rejected = rejectedNativeDownloadPath(destination);
    const auto part = downloadPart(incoming);
    const auto previousPart = downloadPart(destination);
    const auto validateBytes = [](const fs::path& candidate) {
        if (regularFileBytes(candidate) != gebcoNativeBytes) {
            throw std::runtime_error("Incomplete native GEBCO 2026 download");
        }
    };
    if (refresh) {
        discardChartDownload(incoming);
        discardChartDownload(rejected);
    }
    // Revalidate a previously rejected file in case the failure was temporary.
    // Leave it marked as rejected until a complete scan succeeds.
    const auto staged = !refresh && !fs::exists(incoming) && fs::exists(rejected) ? rejected : incoming;
    if (!fs::exists(staged)) {
        if (regularFileBytes(previousPart) && !fs::exists(part)) commitChartDownload(previousPart, part);
        const auto stored = regularFileBytes(part);
        if (stored == gebcoNativeBytes) {
            const auto checkpoint = readHttpValidator(httpValidatorFile(part));
            const bool hasVersion = (!checkpoint.etag.empty() && !checkpoint.etag.starts_with("W/")) ||
                !checkpoint.lastModified.empty();
            if (refresh || !hasVersion) {
                discardChartDownload(part);
            } else {
                commitChartDownload(part, incoming);
            }
        }
        if (!fs::exists(incoming)) {
            const auto current = refresh ? destination : fs::path{};
            constexpr auto timeoutSeconds = 4 * 60 * 60;
            if (downloadChartPackage(gebco2026GlobalUrl, incoming, gebcoNativeBytes, validateBytes,
                                     stop, current, timeoutSeconds, nullptr, progress, true) == destination) {
                // An unchanged server resource says nothing about the bytes
                // still readable at the installed path.
                try {
                    openWorldDownload(destination, gebcoNativeColumns, true).verify(stop);
                    return;
                } catch (const DownloadCanceled&) {
                    throw;
                } catch (const std::runtime_error&) {
                    if (stop.stop_requested()) throw DownloadCanceled();
                    discardChartDownload(part);
                    downloadChartPackage(gebco2026GlobalUrl, incoming, gebcoNativeBytes, validateBytes,
                                         stop, {}, timeoutSeconds, nullptr, progress, true);
                }
            }
        }
    }
    try {
        openWorldDownload(staged, gebcoNativeColumns, true).verify(stop);
    } catch (const DownloadCanceled&) {
        throw;
    } catch (const std::runtime_error& error) {
        if (stop.stop_requested()) throw DownloadCanceled();
        commitChartDownload(staged, rejected);
        throw std::runtime_error("Staged native GEBCO grid failed verification: " + std::string(error.what()) +
                                 ". Retry without --refresh to verify the retained file, or add --refresh to replace it.");
    }
    if (stop.stop_requested()) throw DownloadCanceled();
    commitChartDownload(staged, destination);
    if (staged != rejected) discardChartDownload(rejected);
    discardChartDownload(part);
    discardChartDownload(previousPart);
}

void installLevel(const fs::path& cache, Resolution resolution, bool offline, ExistingGrid policy,
                  const WorldReliefProgress& progress, std::stop_token stop) {
    const auto destination = gridPath(cache, resolution);
    std::optional<CacheLock> lock;
    if (!offline) {
        fs::create_directories(destination.parent_path());
        lock.emplace(destination.string() + ".lock", stop);
    }
    const bool pendingNative = resolution == Resolution::full && !offline &&
        (fs::exists(nativeDownloadPath(destination)) || fs::exists(rejectedNativeDownloadPath(destination)));
    if (policy != ExistingGrid::refresh && !pendingNative) {
        try {
            const Raster existing(destination);
            if (policy == ExistingGrid::verify) existing.verify(stop);
            return;
        } catch (const DownloadCanceled&) {
            throw;
        } catch (const std::runtime_error&) {
            if (offline) throw std::runtime_error("World relief " + std::string(worldReliefResolutionName(resolution)) +
                                                  " grid is missing or invalid in offline mode");
        }
    }
    DownloadProgress report;
    if (progress) report = [&](std::uint64_t bytes, std::uint64_t total) { progress(resolution, bytes, total); };
    if (resolution == Resolution::full) {
        installNativeWorld(destination, policy == ExistingGrid::refresh, report, stop);
        return;
    }
    const auto stride = resolution == Resolution::coarse ? 64U : 16U;
    const auto url = gebcoSubsetUrl({-180, -90, 180, 90}, stride);
    const auto byteLimit = (resolution == Resolution::coarse ? 8ULL : 96ULL) * 1024 * 1024;
    StagedFile staged(destination);
    checkSpace(staged.path().parent_path(), byteLimit);
    HttpFetchOptions options;
    options.timeoutSeconds = resolution == Resolution::coarse ? 60 : 600;
    options.progress = progress ? &report : nullptr;
    HttpFetchResult outcome;
    fetchHttps(url, staged.path(), byteLimit, stop, options, outcome);
    if (stop.stop_requested()) throw DownloadCanceled();
    openWorldDownload(staged.path(), static_cast<int>(gebcoNativeColumns / stride), false).verify(stop);
    if (stop.stop_requested()) throw DownloadCanceled();
    staged.publish();
}

WorldReliefLevel inspectLevel(const fs::path& file, Resolution resolution, bool staged, bool verify) {
    WorldReliefLevel status{.resolution = resolution, .bytes = regularFileBytes(file), .staged = staged};
    try {
        const auto raster = staged ? openWorldDownload(file, gebcoNativeColumns, true) : Raster(file);
        status.columns = raster.columns;
        status.rows = raster.rows;
        status.arcSeconds = raster.projection[1] * 3600;
        if (verify) raster.verify({}, std::max(1U, std::thread::hardware_concurrency()));
        status.valid = true;
    } catch (const std::exception& exception) {
        std::clog << file.filename().string() << ": " << exception.what() << '\n';
    }
    return status;
}

} // namespace

WorldReliefResolution parseWorldReliefResolution(std::string_view value) {
    for (const auto resolution : resolutions) {
        if (worldReliefResolutionName(resolution) == value) return resolution;
    }
    throw std::invalid_argument("Choose coarse, medium or full world relief");
}

std::string_view worldReliefResolutionName(WorldReliefResolution resolution) {
    switch (resolution) {
        case Resolution::coarse: return "coarse";
        case Resolution::medium: return "medium";
        case Resolution::full: return "full";
    }
    throw std::invalid_argument("Invalid world relief resolution");
}

void installWorldRelief(const fs::path& cache, Resolution resolution, bool offline, bool refresh,
                        const WorldReliefProgress& progress, std::stop_token stop) {
    for (const auto level : resolutions) {
        if (stop.stop_requested()) throw DownloadCanceled();
        auto policy = ExistingGrid::reuse;
        if (refresh && !offline) {
            // Verified fallbacks need no replacement space during native refresh.
            policy = resolution == Resolution::full && level != resolution ? ExistingGrid::verify : ExistingGrid::refresh;
        }
        installLevel(cache, level, offline, policy, progress, stop);
        if (level == resolution) break;
    }
    // Prepare the root and its source metadata while the files are warm.
    // A later viewer can select a tier before initializing GDAL.
    (void)WorldTerrainSource(cache).load({}, stop);
}

void importWorldRelief(const fs::path& cache, Resolution resolution, const fs::path& source) {
    const auto bytes = fs::file_size(source);
    if (bytes > fullLimit || (resolution != Resolution::full && bytes > threeGiB)) {
        throw std::runtime_error("World relief grid exceeds the import size limit");
    }
    const auto destination = gridPath(cache, resolution);
    StagedFile staged(destination);
    const CacheLock lock(destination.string() + ".lock", {});
    checkSpace(staged.path().parent_path(), bytes);
    fs::copy_file(source, staged.path(), fs::copy_options::overwrite_existing);
    {
        const Raster imported(staged.path());
        if (resolution == Resolution::coarse && (imported.columns > 3600 || imported.rows > 1800)) {
            throw std::runtime_error("Import at most 3600 columns and 1800 rows for coarse world relief");
        }
        imported.verify();
    }
    staged.publish();
    std::error_code ignored;
    fs::remove(httpValidatorFile(destination), ignored);
    (void)WorldTerrainSource(cache).load({});
}

std::vector<WorldReliefLevel> worldReliefStatus(const fs::path& cache, bool verify) {
    std::vector<WorldReliefLevel> result;
    for (const auto resolution : resolutions) {
        std::error_code error;
        const auto path = gridPath(cache, resolution);
        if (resolution == Resolution::full) {
            const auto incoming = nativeDownloadPath(path);
            const auto bytes = std::max(regularFileBytes(downloadPart(incoming)), regularFileBytes(downloadPart(path)));
            if (bytes > 0) {
                result.push_back({.resolution = resolution, .bytes = bytes, .partial = true});
            }
            if (fs::is_regular_file(incoming, error)) result.push_back(inspectLevel(incoming, resolution, true, verify));
            const auto rejected = rejectedNativeDownloadPath(path);
            if (fs::is_regular_file(rejected, error)) {
                result.push_back({.resolution = resolution, .bytes = regularFileBytes(rejected), .staged = true});
            }
        }
        if (fs::is_regular_file(path, error)) result.push_back(inspectLevel(path, resolution, false, verify));
    }
    return result;
}

std::optional<WorldReliefLevel> packagedWorldReliefStatus(bool verify) {
    const auto path = packagedTerrainGrid();
    if (path.empty()) return {};
    return inspectLevel(path, Resolution::coarse, false, verify);
}

} // namespace chart
