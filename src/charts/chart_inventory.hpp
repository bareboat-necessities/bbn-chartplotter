/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "core/chart.hpp"

#include <filesystem>
#include <optional>
#include <span>
#include <stop_token>
#include <string>
#include <vector>

namespace chart {

class ResourceManager;

enum class ChartProvider { noaa, local };

// A discoverable base cell. This record owns no decoded features or meshes.
// Coverage boxes are candidate hints in WGS84 degrees, with unwrapped east
// longitudes allowed across the antimeridian.
struct ChartInventoryCell {
    ChartProvider provider{ChartProvider::local};
    std::filesystem::path source;
    std::string member;
    std::string cell;
    std::string edition;
    std::string update;
    std::string fingerprint;
    std::uint32_t compilationScale{};
    std::uint32_t usageBand{};
    std::vector<Bounds> coverage;
    std::optional<std::size_t> archiveIndex;

    [[nodiscard]] std::string id() const;
};

struct ChartInventory {
    std::vector<ChartInventoryCell> cells;
    std::vector<std::string> errors;

    [[nodiscard]] Bounds projectedBounds() const;
};

std::vector<std::filesystem::path> listLocalChartInputs(const std::filesystem::path& input,
                                                        std::stop_token stop = {});

// Discover loose .000 cells and ZIP members, including archives in directories.
// Invalid sources are reported alongside the cells that remain available.
ChartInventory discoverLocalChartInventory(std::span<const std::filesystem::path> inputs,
                                           const std::filesystem::path& cacheDirectory,
                                           std::stop_token stop = {}, const ResourceManager* resources = nullptr);

} // namespace chart
