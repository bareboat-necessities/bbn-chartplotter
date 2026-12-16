/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include <cstdint>
#include <filesystem>
#include <stop_token>
#include <string>
#include <string_view>
#include <vector>

namespace chart {

class ResourceManager;

inline constexpr std::string_view brazilRasterSnapshotDate = "2025-11-13";
inline constexpr std::string_view brazilRasterSnapshotUrl =
    "https://github.com/chartcatalogs/br_rnc_archive/releases/download/2025-11-13/br_rnc-20251113.tar.xz";

struct BrazilRasterSheetInputs {
    std::string chartNumber;
    std::vector<std::filesystem::path> files;
};

// Retain a private copy of the historical snapshot after verifying its pinned digest.
[[nodiscard]] std::filesystem::path brazilRasterSnapshotPath(const std::filesystem::path& cacheDirectory);
[[nodiscard]] std::filesystem::path brazilRasterBlockDirectory(const std::filesystem::path& cacheDirectory);
[[nodiscard]] bool hasCachedBrazilRasterSnapshot(const std::filesystem::path& cacheDirectory);
// Inspect the block directory once per discovery pass. Extraction verifies
// the digest again before exposing any bytes to the decoder.
class BrazilRasterAvailability {
public:
    explicit BrazilRasterAvailability(const std::filesystem::path& cache);
    [[nodiscard]] bool any() const { return full_ || blocks_; }
    [[nodiscard]] bool full() const { return full_; }
    [[nodiscard]] bool contains(std::string_view chartNumber) const;

private:
    bool full_{};
    std::uint32_t blocks_{};
};
void verifyBrazilRasterSnapshot(const std::filesystem::path& archive, std::stop_token stop = {});
[[nodiscard]] std::filesystem::path downloadBrazilRasterSnapshot(const std::filesystem::path& cacheDirectory,
    std::stop_token stop = {}, const ResourceManager* resources = nullptr);

// Size and inputs of one sheet in the pinned archive. The selected inputs are
// extracted into a new, caller-owned staging directory.
[[nodiscard]] std::uint64_t brazilRasterSnapshotSheetBytes(std::string_view chartNumber);
[[nodiscard]] BrazilRasterSheetInputs extractBrazilRasterSnapshotSheet(const std::filesystem::path& cacheDirectory,
    const std::filesystem::path& staging, std::string_view chartNumber, const ResourceManager* resources,
    std::stop_token stop, bool offline);

// Extract only original BSB and KAP files to a new, caller-owned staging directory.
void extractBrazilRasterSnapshot(const std::filesystem::path& archive, const std::filesystem::path& staging,
                                 std::stop_token stop = {}, const ResourceManager* resources = nullptr);

// Keep separate directory copies of a chart distinct so imports can compare their editions.
[[nodiscard]] std::vector<BrazilRasterSheetInputs> discoverBrazilRasterSheets(const std::filesystem::path& folder,
                                                                              std::stop_token stop = {});

} // namespace chart
