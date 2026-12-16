/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "downloader/chart_provider.hpp"

namespace chart {

inline constexpr auto peruRasterCatalogueUrl = "https://www.dhn.mil.pe/portal/cartas-raster";
inline constexpr auto peruRasterTermsUrl = peruRasterCatalogueUrl;
inline constexpr auto peruRasterProducer = spelling(ChartProducer::peru);
inline constexpr std::uint64_t peruRasterCatalogueBytes = 512ULL << 10;

// Verified KAP envelopes and matching DIHIDRONAV package URLs. No I/O.
[[nodiscard]] const std::vector<ProviderCell>& peruRasterSheets();
[[nodiscard]] bool peruRasterCoverageIntersects(Bounds view);
[[nodiscard]] std::vector<ProviderCell> readPeruRasterCatalogue(const std::filesystem::path& path,
                                                               std::stop_token stop = {});
[[nodiscard]] std::vector<ProviderCell> cachedPeruRasterPackages(const std::filesystem::path& cache,
                                                                std::stop_token stop = {});

} // namespace chart
