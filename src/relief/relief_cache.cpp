/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "relief/relief_cache.hpp"

#include "relief/relief_mesh.hpp"
#include "util/gdal_registration.hpp"

#include <gdal_priv.h>

#include <iostream>

namespace chart {
namespace {

namespace fs = std::filesystem;

template<class Visitor>
void visitCacheFiles(const fs::path& directory, const Visitor& visit) {
    std::error_code error;
    if (!fs::is_directory(fs::symlink_status(directory, error))) return;
    for (fs::recursive_directory_iterator it(directory, fs::directory_options::skip_permission_denied, error), end;
         !error && it != end; it.increment(error)) {
        std::error_code statusError;
        if (fs::is_regular_file(it->symlink_status(statusError))) visit(it->path());
    }
}

std::uintmax_t bytes(const fs::path& path) {
    std::error_code error;
    const auto size = fs::file_size(path, error);
    return error ? 0 : size;
}

bool readableRaster(const fs::path& path) {
    registerGdalDrivers();
    const char* drivers[] = {"GTiff", "netCDF", nullptr};
    const std::unique_ptr<GDALDataset, decltype(&GDALClose)> raster(
        static_cast<GDALDataset*>(GDALOpenEx(path.c_str(), GDAL_OF_RASTER | GDAL_OF_READONLY,
                                             drivers, nullptr, nullptr)), GDALClose);
    if (!raster) return false;
    const auto width = raster->GetRasterXSize();
    const auto height = raster->GetRasterYSize();
    if (width < 1 || width > 2048 || height < 1 || height > 2048 || raster->GetRasterCount() < 1) return false;
    constexpr int rows = 32;
    std::vector<float> samples(static_cast<std::size_t>(width) * rows);
    for (int row = 0; row < height; row += rows) {
        const auto lines = std::min(rows, height - row);
        if (raster->GetRasterBand(1)->RasterIO(GF_Read, 0, row, width, lines, samples.data(), width, lines,
                GDT_Float32, 0, 0, nullptr) != CE_None) return false;
    }
    return true;
}

} // namespace

ReliefCacheStatus reliefCacheStatus(const fs::path& cache, bool verify) {
    ReliefCacheStatus result;
    const auto invalid = [&](const fs::path& path) {
        ++result.invalid;
        std::clog << "Invalid relief cache entry " << path.string() << '\n';
    };
    for (const auto& provider : reliefProviders()) {
        visitCacheFiles(cache / "relief-v1" / reliefProviderCacheKey(provider.id), [&](const fs::path& path) {
            result.sourceBytes += bytes(path);
            if (provider.id == ReliefProvider::gebco && path.filename().string().ends_with(".tid.nc")) {
                auto elevation = path.stem();
                elevation.replace_extension(".nc");
                if (verify && !validGebcoTypeIdentifiers(path.parent_path() / elevation, path)) invalid(path);
                return;
            }
            if (path.extension() != ".tif" && path.extension() != ".nc") return;
            ++result.sourceTiles[static_cast<std::size_t>(provider.id)];
            if (verify && !readableRaster(path)) invalid(path);
        });
    }
    visitCacheFiles(cache / reliefMeshCacheDirectory, [&](const fs::path& path) {
        if (path.extension() != ".mesh") return;
        ++result.meshes;
        result.meshBytes += bytes(path);
        if (verify && !readReliefMesh(path, false)) invalid(path);
    });
    return result;
}

CachePruneResult pruneReliefMeshes(const fs::path& cache, std::uintmax_t limit) {
    struct Entry {
        fs::file_time_type used;
        fs::path path;
        std::uintmax_t size;
    };
    std::vector<Entry> entries;
    std::uintmax_t total{};
    visitCacheFiles(cache / reliefMeshCacheDirectory, [&](const fs::path& path) {
        if (path.extension() != ".mesh") return;
        std::error_code error;
        const auto used = fs::last_write_time(path, error);
        if (error) return;
        const auto size = bytes(path);
        total += size;
        entries.push_back({used, path, size});
    });
    std::ranges::sort(entries, {}, &Entry::used);
    const auto unused = fs::file_time_type::clock::now() - std::chrono::days(30);
    CachePruneResult result;
    for (const auto& entry : entries) {
        if (entry.used >= unused && total <= limit) break;
        std::error_code error;
        if (fs::last_write_time(entry.path, error) != entry.used || error) continue;
        if (fs::remove(entry.path, error)) {
            ++result.entries;
            result.bytes += entry.size;
            total -= entry.size;
        }
    }
    return result;
}

} // namespace chart
