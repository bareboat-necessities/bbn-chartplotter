/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "platform/files.hpp"
#include "util/xxhash64.hpp"

#include <array>
#include <filesystem>
#include <string>
#include <string_view>
#include <sys/stat.h>

namespace chart::relief_detail {

inline std::string fileIdentity(const chart::platform::FileInfo& info) {
    return std::to_string(info.st_size) + ":" + std::to_string(info.st_mtim.tv_sec) + "." +
           std::to_string(info.st_mtim.tv_nsec) + ":" + std::to_string(info.st_ctim.tv_sec) + "." +
           std::to_string(info.st_ctim.tv_nsec);
}

// These local NetCDF and GeoTIFF inputs may have GDAL metadata, masks,
// overviews, or georeferencing alongside the main file. Stat the recognized
// companions even on a cache hit so adding or removing one changes identity.
inline std::string rasterSidecarIdentity(const std::filesystem::path& path, bool netcdf) {
    Xxh64 fingerprint;
    bool found = false;
    const auto include = [&](const auto& sidecar) {
        chart::platform::FileInfo info{};
        if (chart::platform::stat(sidecar, &info) != 0 || !S_ISREG(info.st_mode)) return;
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
    return found ? "-sidecars-" + std::to_string(fingerprint.value()) : std::string{};
}

inline std::string rawTiffIdentity(const chart::platform::FileInfo& info) {
    // Separate these keys from meshes prepared with the older coverage test.
    return "tiff-v2:" + std::to_string(info.st_dev) + ':' + std::to_string(info.st_ino) + ':' + fileIdentity(info);
}

inline std::string rawTiffIdentity(const std::filesystem::path& path) {
    chart::platform::FileInfo info{};
    if (chart::platform::lstat(path, &info) != 0 || !S_ISREG(info.st_mode)) return {};
    return rawTiffIdentity(info) + rasterSidecarIdentity(path, false);
}

} // namespace chart::relief_detail
