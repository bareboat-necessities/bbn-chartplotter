/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "enc/feature_model.hpp"

#include <charconv>
#include <filesystem>
#include <span>
#include <stop_token>

namespace chart {

// A shared advisory lease protects immutable generation artifacts across
// threads and processes, including an offline relief job holding a chart.
class DatasetGeneration {
public:
    DatasetGeneration(const std::filesystem::path& cacheDirectory, DatasetVersionRef version,
                      std::filesystem::path featureDatabase, std::stop_token stop = {});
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

// Preserve the established Linux cache layout. On Windows, keep even the
// directories around the mesh short enough for ordinary user profiles when
// the OS has not opted in to long paths. The full record order is retained.
#ifdef _WIN32
inline constexpr std::string_view preparedMeshDirectory = "p";
inline constexpr std::string_view preparedOrderDigits = "0123456789abcdef";
#else
inline constexpr std::string_view preparedMeshDirectory = "prepared";
inline constexpr std::string_view preparedOrderDigits = "0123456789";
#endif

[[nodiscard]] inline std::string preparedOrderPrefix(std::string_view version) {
#ifdef _WIN32
    constexpr std::string_view prefix = "enc-pages-";
    if (version.starts_with(prefix)) version.remove_prefix(prefix.size());
#endif
    return std::string(version) + '-';
}

[[nodiscard]] inline std::string preparedMeshOrder(std::string_view version, std::uint64_t order) {
#ifdef _WIN32
    char encoded[16];
    const auto result = std::to_chars(encoded, encoded + sizeof(encoded), order, 16);
    return preparedOrderPrefix(version) + std::string(encoded, result.ptr);
#else
    return preparedOrderPrefix(version) + std::to_string(order);
#endif
}

[[nodiscard]] bool datasetGenerationFingerprint(std::string_view fingerprint);
// The lease file is outside the bundle and is never unlinked by normal
// pruning, so a waiting opener and a collector always lock the same inode.
[[nodiscard]] std::filesystem::path datasetGenerationLock(const std::filesystem::path& bundle);
// Open a regular lease file. The caller owns the descriptor or receives -1 and errno.
[[nodiscard]] int openDatasetGenerationLease(const std::filesystem::path& bundle, bool create = false);
// Flush the artifact and its directories through the cache root before any
// SQLite transaction can make a reference to it visible.
void syncGenerationArtifact(const std::filesystem::path& artifact, const std::filesystem::path& cacheRoot);
void syncGenerationArtifacts(std::span<const std::filesystem::path> artifacts, const std::filesystem::path& cacheRoot);

} // namespace chart
