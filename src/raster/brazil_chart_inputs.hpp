/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include <filesystem>
#include <stop_token>
#include <string>
#include <string_view>
#include <vector>

namespace chart {

inline constexpr std::string_view brazilRasterSnapshotDate = "2025-11-13";
inline constexpr std::string_view brazilRasterSnapshotUrl =
    "https://github.com/chartcatalogs/br_rnc_archive/releases/download/2025-11-13/br_rnc-20251113.tar.xz";

struct BrazilRasterSheetInputs {
    std::string chartNumber;
    std::vector<std::filesystem::path> files;
};

// Retain a private copy of the historical snapshot after verifying its pinned digest.
[[nodiscard]] std::filesystem::path downloadBrazilRasterSnapshot(const std::filesystem::path& cacheDirectory,
                                                                 std::stop_token stop = {});

// Extract only original BSB and KAP files to a new, caller-owned staging directory.
void extractBrazilRasterSnapshot(const std::filesystem::path& archive, const std::filesystem::path& staging,
                                std::stop_token stop = {});

// Keep separate directory copies of a chart distinct so imports can compare their editions.
[[nodiscard]] std::vector<BrazilRasterSheetInputs> discoverBrazilRasterSheets(const std::filesystem::path& folder,
                                                                              std::stop_token stop = {});

} // namespace chart
