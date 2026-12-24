/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "enc/feature_model.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <filesystem>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>

namespace chart {

// A shared advisory lease protects immutable generation artifacts across
// threads and processes, including an offline relief job holding a chart.
class DatasetGeneration {
public:
    DatasetGeneration(const std::filesystem::path& cacheDirectory, DatasetVersionRef version,
                      std::filesystem::path featureDatabase, std::stop_token stop = {}, bool packed = false);
    ~DatasetGeneration();
    DatasetGeneration(const DatasetGeneration&) = delete;
    DatasetGeneration& operator=(const DatasetGeneration&) = delete;

    [[nodiscard]] const DatasetVersionRef& version() const { return version_; }
    [[nodiscard]] const std::filesystem::path& featureDatabase() const { return featureDatabase_; }
    [[nodiscard]] const std::filesystem::path& bundle() const { return bundle_; }

private:
    DatasetVersionRef version_;
    std::filesystem::path featureDatabase_;
    std::filesystem::path bundle_;
    int lease_{-1};
};

inline constexpr std::string_view generationDirectory = "dataset-generations";

// Keep the same short relative paths on every platform, including Windows
// profiles without long paths. Hex encodes the full 64-bit record order.
inline constexpr std::string_view preparedMeshDirectory = "p";
// Reusable triangulations. Never synced: a later portrayal can rebuild them.
inline constexpr std::string_view areaGeometryDirectory = "geometry";
inline constexpr std::string_view preparedOrderDigits = "0123456789abcdef";

[[nodiscard]] inline std::string preparedOrderPrefix(std::string_view version) {
    constexpr std::string_view prefix = "enc-pages-";
    if (version.starts_with(prefix)) version.remove_prefix(prefix.size());
    return std::string(version) + '-';
}

[[nodiscard]] inline std::string preparedMeshOrder(std::string_view version, std::uint64_t order) {
    char encoded[16];
    const auto result = std::to_chars(encoded, encoded + sizeof(encoded), order, 16);
    return preparedOrderPrefix(version) + std::string(encoded, result.ptr);
}

// Installed packs may keep versions 16 and 17, which are stored in the same way.
// Their light rings and sectors keep a fixed size on the map. The hazards of
// version 16 also have no depth ranks, so overlapping ones keep their former order.
inline constexpr std::array<std::string_view, 3> packMeshVersions{"enc-pages-18", "enc-pages-17", "enc-pages-16"};

[[nodiscard]] inline bool supportedPackMesh(std::string_view version) {
    return std::ranges::find(packMeshVersions, version) != packMeshVersions.end();
}

[[nodiscard]] inline bool supportedPackMeshOrder(std::string_view directory) {
    return std::ranges::any_of(packMeshVersions, [&](std::string_view version) {
        return directory.starts_with(preparedOrderPrefix(version));
    });
}

[[nodiscard]] bool datasetGenerationFingerprint(std::string_view fingerprint);
// The spelling of a dataset source in feature rows and inventory revisions:
// relative to the cache directory for files inside it, otherwise unchanged.
[[nodiscard]] std::string datasetSourceRecord(const std::filesystem::path& cacheDirectory, std::string_view source);

// Each feature database that indexes a generation has a ledger file in the
// bundle, so collection can retire its rows before removing the bundle. A
// database inside the cache is listed relative to the cache directory.
inline constexpr std::string_view generationLedgerDirectory = "feature-stores";
[[nodiscard]] std::string generationLedgerEntry(const std::filesystem::path& cacheDirectory,
                                                const std::filesystem::path& database);
[[nodiscard]] std::filesystem::path generationLedger(const std::filesystem::path& bundle, std::string_view entry,
                                                     std::stop_token stop = {});
// Throws when the listed database is missing.
[[nodiscard]] std::filesystem::path generationLedgerDatabase(const std::filesystem::path& cacheDirectory,
                                                             const std::filesystem::path& ledger);
// The lease file is outside the bundle and is never unlinked by normal
// pruning, so a waiting opener and a collector always lock the same inode.
[[nodiscard]] std::filesystem::path datasetGenerationLock(const std::filesystem::path& bundle);
// Open a regular lease file. The caller owns the descriptor or receives -1 and errno.
[[nodiscard]] int openDatasetGenerationLease(const std::filesystem::path& bundle, bool create = false);
// After a file has been synchronized before rename, only the directory
// entries between its final location and the cache root need a barrier.
void syncGenerationDirectory(const std::filesystem::path& directory, const std::filesystem::path& cacheRoot);
// Flush the artifact and its directories through the cache root before any
// SQLite transaction can make a reference to it visible.
void syncGenerationArtifact(const std::filesystem::path& artifact, const std::filesystem::path& cacheRoot);
void syncGenerationArtifacts(std::span<const std::filesystem::path> artifacts, const std::filesystem::path& cacheRoot,
                             std::stop_token stop = {});

} // namespace chart
