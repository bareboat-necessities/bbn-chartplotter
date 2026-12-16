/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "downloader/chart_provider.hpp"

namespace chart {

inline constexpr auto brazilRasterProducer = spelling(ChartProducer::brazil);

[[nodiscard]] bool brazilRasterCoverageIntersects(Bounds view);
class BrazilRasterAvailability;
void addBrazilRasterSnapshotCoverage(ProviderCatalogue& catalogue, const BrazilRasterAvailability* local = nullptr);
void addCachedBrazilRasterPackage(ProviderCatalogue& catalogue, const std::string& number);

} // namespace chart
