/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "downloader/chart_provider.hpp"

namespace chart {

inline constexpr auto peruRasterCatalogueUrl = "https://www.dhn.mil.pe/portal/cartas-raster";
inline constexpr auto sehinavCatalogueUrl = "https://www.dhn.mil.pe/sehinav/index.php?seccion=carta_bsb";
inline constexpr auto sehinavTermsUrl = "https://www.dhn.mil.pe/sehinav/index.php?seccion=carta_raster";
inline constexpr auto sehinavCatalogueFile = "sehinav.html";
inline constexpr auto peruRasterTermsUrl = peruRasterCatalogueUrl;
inline constexpr auto peruRasterProducer = spelling(ChartProducer::peru);
inline constexpr std::uint64_t peruRasterCatalogueBytes = 512ULL << 10;

// Verified KAP envelopes and matching DIHIDRONAV and SEHINAV package URLs. No I/O.
[[nodiscard]] const std::vector<ProviderCell>& peruRasterSheets();
[[nodiscard]] bool peruRasterCoverageIntersects(Bounds view);
// Lightweight overview hints from the same validated snapshot as the loader.
[[nodiscard]] std::vector<Bounds> peruRasterHints(const ProviderCatalogue& catalogue);
[[nodiscard]] std::vector<ProviderCell> readPeruRasterCatalogue(const std::filesystem::path& path,
                                                               std::stop_token stop = {});
[[nodiscard]] std::vector<ProviderCell> readSehinavCatalogue(const std::filesystem::path& path,
                                                            std::stop_token stop = {});
[[nodiscard]] std::vector<ProviderCell> cachedPeruRasterPackages(const std::filesystem::path& cache,
                                                                std::stop_token stop = {});

} // namespace chart
