/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "core/chart.hpp"

#include <filesystem>
#include <optional>
#include <stop_token>
#include <string_view>

namespace chart {

class InventoryStore;
class RasterTileCache;
class ResourceManager;
struct ChartMeshRequest;
struct InventoryRevision;
struct ProviderCell;

// Validate the package directory and bound the selected KAP panel inventory.
void validateRasterPackage(const std::filesystem::path& package, std::stop_token stop,
                           const ResourceManager* resources);

// The caller holds a shared lease on the downloaded package while validating
// and publishing its independently leased raster generation.
std::optional<Chart> loadRasterGeneration(const ProviderCell& cell, const std::filesystem::path& saved,
    std::string_view packageFingerprint, const std::filesystem::path& cache, InventoryStore& inventory,
    const std::optional<InventoryRevision>& installed, const ChartMeshRequest& request, bool warmOnly,
    std::uint64_t portrayalRevision, const ResourceManager* resources, std::stop_token stop,
    RasterTileCache* tileCache = nullptr);

std::optional<Chart> loadPublishedRaster(const InventoryRevision& revision, const std::filesystem::path& cache,
    const ChartMeshRequest& request, bool warmOnly, std::uint64_t portrayalRevision,
    const ResourceManager* resources, std::stop_token stop, RasterTileCache* tileCache = nullptr);

} // namespace chart
