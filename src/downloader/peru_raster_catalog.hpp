/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "downloader/chart_provider.hpp"

namespace chart {

inline constexpr auto peruRasterCatalogueUrl = "https://www.dhn.mil.pe/portal/cartas-raster";
inline constexpr auto peruRasterTermsUrl = peruRasterCatalogueUrl;
inline constexpr auto peruRasterProducer = "Dirección de Hidrografía y Navegación (DIHIDRONAV)";
inline constexpr std::uint64_t peruRasterCatalogueBytes = 512ULL << 10;

[[nodiscard]] bool peruRasterCoverageIntersects(Bounds view);
[[nodiscard]] std::vector<ProviderCell> readPeruRasterCatalogue(const std::filesystem::path& path,
                                                               std::stop_token stop = {});
[[nodiscard]] std::vector<ProviderCell> cachedPeruRasterPackages(const std::filesystem::path& cache,
                                                                std::stop_token stop = {});

} // namespace chart
