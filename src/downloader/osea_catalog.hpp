/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/
#pragma once

#include "downloader/chart_provider.hpp"

namespace chart {

inline constexpr std::string_view oseaCatalogUrl =
    "https://github.com/bareboat-necessities/osm-chart-tiles/releases/download/tiles-europe-catalog-v3/catalog.json";

struct OseaPack {
    std::string id, url;
    std::uint64_t bytes;
};

struct OseaSlice {
    std::uint32_t offset{}, length{};
    std::uint64_t featureCount{};
    std::array<std::uint8_t, 32> digest;
    std::shared_ptr<const OseaPack> pack;
    Bounds display;
};

std::vector<ProviderCell> readOseaCatalogue(const std::filesystem::path&, std::stop_token);
// Rank at most four cached neighbors after the visible downloads finish.
std::vector<std::string> oseaReadAhead(const ProviderCatalogue&, const std::filesystem::path& cache,
                                      const ChartViewport&, unsigned prefetchNm, std::stop_token);
void validateOseaPack(const std::filesystem::path&, const ProviderCell&, std::stop_token);
void extractOseaTile(const std::filesystem::path& pack, const ProviderCell& cell,
                     const std::filesystem::path& target, std::stop_token);

} // namespace chart
