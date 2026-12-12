/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "downloader/chart_provider.hpp"

namespace chart {

inline constexpr auto brazilRasterCatalogueUrl = "https://www.marinha.mil.br/chm/dados-do-segnav/cartas-raster";
inline constexpr auto brazilRasterProducer = "Diretoria de Hidrografia e Navegação (DHN) / Centro de Hidrografia da Marinha (CHM)";
inline constexpr std::uint64_t brazilRasterCatalogueBytes = 2ULL << 20;

[[nodiscard]] bool brazilRasterCoverageIntersects(Bounds view);
[[nodiscard]] bool brazilRasterSnapshotHasSheet(std::string_view cell);
void addBrazilRasterSnapshotCoverage(ProviderCatalogue& catalogue);
[[nodiscard]] std::vector<ProviderCell> readBrazilRasterCatalogue(const std::filesystem::path& path,
                                                                  std::stop_token stop = {});

} // namespace chart
