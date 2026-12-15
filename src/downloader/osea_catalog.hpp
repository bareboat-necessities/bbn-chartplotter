/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/
#pragma once

#include "downloader/chart_provider.hpp"

namespace chart {

inline constexpr std::string_view oseaCatalogUrl =
    "https://github.com/bareboat-necessities/osm-chart-tiles/releases/download/tiles-europe-v1/catalog.json";
inline constexpr auto oseaRelease = oseaCatalogUrl.substr(0, oseaCatalogUrl.rfind('/') + 1);

struct OseaSlice {
    std::uint64_t offset{}, length{};
    std::string sha256;
    Bounds display;
};

std::vector<ProviderCell> readOseaCatalogue(const std::filesystem::path&, std::stop_token);
// Rank at most four cached neighbors after the visible downloads finish.
std::vector<std::string> oseaReadAhead(const ProviderCatalogue&, const std::filesystem::path& cache,
                                      const ChartViewport&, unsigned prefetchNm, std::stop_token);
void validateOseaPack(const std::filesystem::path&, const ProviderCell&, std::stop_token);
void validateOseaTile(const std::filesystem::path&, std::string_view sha256, std::stop_token);
void recoverOseaTile(const std::filesystem::path& cache, std::string_view cell, std::string_view sha256,
                     const std::filesystem::path& target, std::stop_token);
void extractOseaTile(const std::filesystem::path& pack, const ProviderCell& cell,
                     const std::filesystem::path& target, std::stop_token);

} // namespace chart
