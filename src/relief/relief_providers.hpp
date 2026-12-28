/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once
#include "facade/include/chart_api/chart/sources.hpp"

#include "core/chart.hpp"

#include <array>
#include <cstddef>
#include <filesystem>
#include <functional>
#include <memory>
#include <utility>
#include <vector>
#include <optional>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>

class GDALDataset;

namespace chart {

struct ReliefProviderInfo {
    ReliefProvider id;
    std::string_view key;
    std::string_view name;
    std::string_view version;
    std::string_view coverage;
    std::string_view datum;
    std::string_view license;
    std::string_view source;
    double nativeMeters;
    bool defaultEnabled;
    bool landOnly;
    bool surveyOnly;
};

[[nodiscard]] std::span<const ReliefProviderInfo, reliefProviderCount> reliefProviders();
[[nodiscard]] const ReliefProviderInfo& reliefProviderInfo(ReliefProvider provider);
[[nodiscard]] std::optional<ReliefProvider> findReliefProvider(std::string_view key);
[[nodiscard]] ReliefProviderSelection defaultReliefProviders();
[[nodiscard]] ReliefProviderSelection parseReliefProviders(std::string_view keys);

// YYYY-specific keys keep native grids from different releases apart.
[[nodiscard]] std::string_view reliefProviderCacheKey(ReliefProvider provider);

using ReliefFetch = std::function<void(std::string_view, const std::filesystem::path&, std::stop_token)>;

// Copernicus publishes one-degree COGs and a public object inventory for each
// dataset. Use the inventory for actual granule coverage and GDAL range reads
// for the requested crop. A worker reuses its parsed coverage across requests.
class CopernicusRelief {
public:
    explicit CopernicusRelief(bool keepOpen = false) : keepOpen_(keepOpen) {}
    bool writeCrop(ReliefProvider provider, Bounds geographic,
                   const std::filesystem::path& cache, const std::filesystem::path& destination,
                   const ReliefFetch& transport, std::stop_token stop);

private:
    struct Coverage {
        bool loaded{};
        std::array<bool, 180 * 360> cells{};
    };
    bool loadCoverage(ReliefProvider provider, const std::filesystem::path& cache,
                      const std::filesystem::path& stage, const ReliefFetch& transport, std::stop_token stop);
    Coverage& coverage(ReliefProvider provider);

    Coverage glo30_, glo90_;
    bool keepOpen_;
    std::vector<std::pair<std::string, std::shared_ptr<GDALDataset>>> recent_;
};

} // namespace chart
