/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "cache/cache_paths.hpp"
#include "cache/source_fingerprint.hpp"
#include "platform/files.hpp"
#include "util/xxhash64.hpp"

#include <array>
#include <exception>
#include <filesystem>
#include <stop_token>
#include <string>
#include <string_view>
#include <vector>
#include <sys/stat.h>

namespace chart::relief_detail {

inline std::string fileIdentity(const chart::platform::FileInfo& info) {
    return std::to_string(info.st_size) + ":" + std::to_string(info.st_mtim.tv_sec) + "." +
           std::to_string(info.st_mtim.tv_nsec) + ":" + std::to_string(info.st_ctim.tv_sec) + "." +
           std::to_string(info.st_ctim.tv_nsec);
}

// These local NetCDF and GeoTIFF inputs may have GDAL metadata, masks,
// overviews, or georeferencing alongside the main file. Look for the
// recognized companions even on a cache hit so adding or removing one
// changes identity.
template<class Visit>
void visitRasterSidecars(const std::filesystem::path& path, bool netcdf, const Visit& visit) {
    const auto include = [&](const std::filesystem::path& sidecar) {
        chart::platform::FileInfo info{};
        if (chart::platform::stat(sidecar, &info) == 0 && S_ISREG(info.st_mode)) visit(sidecar, info);
    };
    for (std::string_view suffix : {".aux.xml", ".aux", ".ovr", ".OVR", ".ovr.aux.xml", ".msk", ".msk.ovr", ".msk.aux.xml"}) {
        auto sidecar = path;
        sidecar += suffix;
        include(sidecar);
    }
    if (!netcdf) {
        for (std::string_view extension : {".tfw", ".TFW", ".tifw", ".TIFW", ".wld", ".WLD",
                                           ".tab", ".TAB", ".xml", ".XML", ".aux", ".AUX",
                                           ".rpb", ".RPB"}) {
            auto sidecar = path;
            sidecar.replace_extension(extension);
            include(sidecar);
        }
        for (std::string_view suffix : {"_rpc.txt", "_RPC.TXT"}) {
            auto sidecar = path;
            sidecar.replace_extension();
            sidecar += suffix;
            include(sidecar);
        }
    }
}

// Detects a changed companion within this process: the identity includes
// device and inode numbers and is never stored.
inline std::string rasterSidecarIdentity(const std::filesystem::path& path, bool netcdf) {
    Xxh64 fingerprint;
    bool found = false;
    visitRasterSidecars(path, netcdf, [&](const std::filesystem::path& sidecar, const chart::platform::FileInfo& info) {
        found = true;
        const auto& name = sidecar.generic_string();
        fingerprint.add(name.data(), name.size() + 1);
        const std::array fields{
            static_cast<std::uint64_t>(info.st_dev), static_cast<std::uint64_t>(info.st_ino),
            static_cast<std::uint64_t>(info.st_size), static_cast<std::uint64_t>(info.st_mtim.tv_sec),
            static_cast<std::uint64_t>(info.st_mtim.tv_nsec), static_cast<std::uint64_t>(info.st_ctim.tv_sec),
            static_cast<std::uint64_t>(info.st_ctim.tv_nsec)
        };
        fingerprint.add(fields.data(), sizeof(fields));
    });
    return found ? "-sidecars-" + std::to_string(fingerprint.value()) : std::string{};
}

// The cache that holds a downloaded raster at
// <cache>/relief-v1/<provider>/<zoom>/<x>/<file>, or an empty path.
inline std::filesystem::path rasterCacheDirectory(const std::filesystem::path& path) {
    const auto provider = path.parent_path().parent_path().parent_path();
    const auto root = provider.parent_path();
    if (root.filename() != "relief-v1" || provider.filename().empty()) return {};
    return root.parent_path();
}

// The place of a raster that every installation agrees on: its path in the
// cache, or only its name elsewhere.
inline std::string rasterLocation(const std::filesystem::path& path) {
    const auto cache = rasterCacheDirectory(path);
    if (cache.empty()) return portablePathText(path.filename());
    return portablePathText(path.lexically_relative(cache));
}

// Identifies the content of a raster and its companions: their names, sizes
// and bytes. A replaced download gets a new identity, while a copy of the
// cache on another machine or operating system keeps it. Digests are
// remembered in the raster's cache, so an unchanged raster is read once.
// Empty when the raster cannot be read.
inline std::string rasterIdentity(const std::filesystem::path& path, bool netcdf, std::stop_token stop = {}) {
    chart::platform::FileInfo info{};
    if (chart::platform::lstat(path, &info) != 0 || !S_ISREG(info.st_mode)) return {};
    std::vector<std::filesystem::path> files{path};
    visitRasterSidecars(path, netcdf, [&](const std::filesystem::path& sidecar, const chart::platform::FileInfo&) {
        files.push_back(sidecar);
    });
    try {
        return "raster-v1:" + fingerprintSources(files, stop, "relief-raster-v1", rasterCacheDirectory(path));
    } catch (const std::exception&) {
        return {};
    }
}

inline std::string rasterIdentity(const std::filesystem::path& path, std::stop_token stop = {}) {
    return rasterIdentity(path, path.extension() == ".nc", stop);
}

} // namespace chart::relief_detail
