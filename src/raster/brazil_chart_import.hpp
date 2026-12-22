/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "raster/brazil_chart_inputs.hpp"

#include <cstddef>
#include <filesystem>
#include <iosfwd>
#include <span>
#include <stop_token>

namespace chart {

class ResourceManager;
struct InventoryRevision;

struct BrazilRasterImportSummary {
    std::size_t imported{}, retained{}, rejected{};
};

[[nodiscard]] bool isImportedBrazilRaster(const InventoryRevision& revision);

[[nodiscard]] BrazilRasterImportSummary importBrazilRasterCharts(std::span<const BrazilRasterSheetInputs> sheets,
    const std::filesystem::path& cache, std::ostream& report, const ResourceManager* resources = nullptr,
    std::stop_token stop = {});

enum class BrazilSnapshotScope { all, indexed };

[[nodiscard]] BrazilRasterImportSummary importBrazilRasterSnapshot(const std::filesystem::path& cache,
    std::ostream& report, const ResourceManager* resources = nullptr, std::stop_token stop = {},
    BrazilSnapshotScope scope = BrazilSnapshotScope::all);

// Install one missing sheet from the fixed snapshot through the normal raster inventory.
void installBrazilRasterSnapshotSheet(const std::filesystem::path& cache, std::string_view chartNumber,
    const ResourceManager* resources, std::stop_token stop, bool offline);

} // namespace chart
