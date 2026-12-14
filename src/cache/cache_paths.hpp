/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include <filesystem>
#include <string>

namespace chart {

std::filesystem::path defaultCacheDirectory();

namespace cache_paths {

inline constexpr auto inventoryName = "chart-inventory.sqlite";
inline constexpr auto noaaCatalogueName = "catalog-v1.txt";
inline constexpr auto meshDirectory = "meshes";

inline std::filesystem::path inventory(const std::filesystem::path& root) {
    return root / inventoryName;
}

inline std::filesystem::path noaaCatalogue(const std::filesystem::path& root) {
    return root / "noaa" / noaaCatalogueName;
}

inline std::filesystem::path noaaArchive(const std::filesystem::path& root, const std::string& cell) {
    return root / "noaa" / (cell + ".zip");
}

} // namespace cache_paths
} // namespace chart
