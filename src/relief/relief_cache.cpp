/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "platform/files.hpp"
#include "relief/relief_cache.hpp"

#include "relief/gebco_grid.hpp"

#include <algorithm>
#include <atomic>
#include <charconv>
#include <functional>
#include <future>
#include <iostream>
#include <iterator>
#include <thread>
#include <vector>

namespace chart {
namespace {

namespace fs = std::filesystem;

struct CacheFile {
    fs::path path;
    ReliefProvider provider{};
    bool identifiers{};
};

// Each file opens, decodes and closes on its own, so all processors can help.
std::vector<const CacheFile*> invalidFiles(const std::vector<CacheFile>& files) {
    std::vector<std::uint8_t> valid(files.size());
    std::atomic<std::size_t> next{};
    const auto check = [&] {
        for (auto i = next++; i < files.size(); i = next++) {
            const auto& [path, provider, identifiers] = files[i];
            // The grid of an identifier file "row.tid.nc" is "row.nc".
            valid[i] = identifiers ?
                validGebcoTypeIdentifiers(path.parent_path() / path.stem().replace_extension(".nc"), path) :
                relief_detail::verifyRawReliefRaster(path, provider);
        }
    };
    std::vector<std::future<void>> workers;
    const auto count = std::min<std::size_t>(std::max(1U, std::thread::hardware_concurrency()), files.size());
    for (std::size_t i = 0; i < count; ++i) workers.push_back(std::async(std::launch::async, check));
    for (auto& worker : workers) worker.get();
    std::vector<const CacheFile*> result;
    for (std::size_t i = 0; i < files.size(); ++i) {
        if (!valid[i]) result.push_back(&files[i]);
    }
    return result;
}

template<class Visitor>
void visitCacheFiles(const fs::path& directory, const Visitor& visit,
                    const std::function<void(const fs::path&, std::error_code)>& scanError = {}) {
    std::error_code error;
    const auto status = fs::symlink_status(directory, error);
    if (error == std::errc::no_such_file_or_directory || (!error && !fs::exists(status))) return;
    if (!error && !fs::is_directory(status)) error = std::make_error_code(std::errc::not_a_directory);
    if (error) {
        if (scanError) scanError(directory, error);
        return;
    }
    const auto options = scanError ? fs::directory_options::none : fs::directory_options::skip_permission_denied;
    fs::recursive_directory_iterator it(directory, options, error), end;
    if (error && scanError) scanError(directory, error);
    while (!error && it != end) {
        const auto path = it->path();
        std::error_code statusError;
        if (fs::is_regular_file(it->symlink_status(statusError))) visit(path);
        if (statusError && scanError) scanError(path, statusError);
        it.increment(error);
        if (error && scanError) scanError(path, error);
    }
}

std::uintmax_t bytes(const fs::path& path) {
    std::error_code error;
    const auto size = fs::file_size(path, error);
    return error ? 0 : size;
}

bool publishedTilePath(const fs::path& relative, std::string_view row) {
    if (std::distance(relative.begin(), relative.end()) != 3) return false;
    const auto index = [](std::string_view name) {
        int value{};
        const auto [end, error] = std::from_chars(name.data(), name.data() + name.size(), value);
        return error == std::errc{} && end == name.data() + name.size() && value >= 0 &&
            std::to_string(value) == name ? value : -1;
    };
    const auto zoom = index(chart::platform::narrow(*relative.begin()));
    if (zoom < 1 || zoom > 18) return false;
    const auto x = index(relative.parent_path().filename().generic_string());
    const auto y = index(row);
    const auto side = 1 << zoom;
    return x >= 0 && x < side && y >= 0 && y < side;
}

} // namespace

ReliefCacheStatus reliefCacheStatus(const fs::path& cache, bool verify) {
    ReliefCacheStatus result;
    std::vector<CacheFile> files;
    std::function<void(const fs::path&, std::error_code)> scanError;
    if (verify) scanError = [&](const fs::path& path, std::error_code error) {
        ++result.invalid;
        std::clog << "Cannot scan relief cache entry " << path.string() << " (" << error.message() << ")\n";
    };
    for (const auto& provider : reliefProviders()) {
        const auto directory = cache / "relief-v1" / reliefProviderCacheKey(provider.id);
        visitCacheFiles(directory, [&](const fs::path& path) {
            result.sourceBytes += bytes(path);
            const bool allowsNetcdf = provider.id == ReliefProvider::gebco || provider.id == ReliefProvider::etopo;
            if (path.extension() != ".tif" && (!allowsNetcdf || path.extension() != ".nc")) return;
            auto row = path.stem();
            const bool identifiers = provider.id == ReliefProvider::gebco && path.extension() == ".nc" &&
                row.extension() == ".tid";
            if (identifiers) row.replace_extension();
            if (!publishedTilePath(path.lexically_relative(directory), row.generic_string())) return;
            if (!identifiers) ++result.sourceTiles[static_cast<std::size_t>(provider.id)];
            if (verify) files.push_back({path, provider.id, identifiers});
        }, scanError);
    }
    for (const auto* file : invalidFiles(files)) {
        ++result.invalid;
        std::clog << "Invalid relief cache entry " << file->path.string() << '\n';
    }
    return result;
}

} // namespace chart
