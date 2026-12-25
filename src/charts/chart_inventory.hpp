/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "core/chart.hpp"

#include <deque>
#include <filesystem>
#include <optional>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>
#include <vector>

namespace chart {

class ResourceManager;

enum class ChartProvider { noaa, local, usace, elwis, euris, brasil, peru, openseamap, cm93 };

// Provider visibility is independent of the feature layers within each chart.
struct ChartProviderSelection {
    unsigned mask{~0U};

    [[nodiscard]] constexpr bool contains(ChartProvider provider) const {
        return (mask & (1U << static_cast<unsigned>(provider))) != 0;
    }
    constexpr void set(ChartProvider provider, bool enabled) {
        const auto bit = 1U << static_cast<unsigned>(provider);
        if (enabled) mask |= bit;
        else mask &= ~bit;
    }
    [[nodiscard]] bool includesCell(std::string_view id) const;
    bool operator==(const ChartProviderSelection&) const = default;
};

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
    std::string issueDate; // Of the last update that was applied.
    std::string fingerprint;
    std::uint32_t compilationScale{};
    std::uint32_t usageBand{};
    std::vector<Bounds> coverage;
    std::optional<std::size_t> archiveIndex;
    // Transient viewport hint for symbols whose anchor is in another tile.
    bool symbolReachOnly{};
    // A split source can be readable without a monolithic package file.
    bool cachedParts{};
    bool pianoOnly{}; // Finer scales at the center, excluded from automatic coverage.

    [[nodiscard]] std::string id() const;
};

// The id() of an installed local chart's source, from its inventory key. A
// source inside the cache is keyed relative to the cache, which is resolved
// against `cacheDirectory`, as the inventory resolves it. Empty for a key
// of another provider.
[[nodiscard]] std::string installedLocalChartId(const std::filesystem::path& cacheDirectory, std::string_view key);

struct DeferredLocalChart {
    std::filesystem::path source;
    std::filesystem::path base;
    std::string fingerprint;
    std::string member;
    std::optional<std::size_t> archiveIndex;
};

struct ChartInventory {
    std::vector<ChartInventoryCell> cells;
    std::vector<std::string> errors;
    std::deque<DeferredLocalChart> deferred;

    [[nodiscard]] Bounds projectedBounds() const;
};

// Estimated GDAL working set for one S-57 base and all its contiguous
// updates. No value means that a whole-cell read would exceed the budget.
std::optional<std::size_t> stockS57Cost(const std::filesystem::path& base, std::size_t budget,
                                        std::stop_token stop);

struct LocalCharts {
    std::vector<std::filesystem::path> sources; // Base cells and ZIPs, sorted.
    std::vector<std::string> errors;            // Files that give no chart.
    std::vector<std::string> warnings;          // Files left out of a chart in use.
};

bool chartArchiveInput(const std::filesystem::path& path);

// Find the charts in cell files, ZIPs and folders. S-101 charts and their
// updates can be spread over several exchange sets. Each is collected in the
// cache directory, which keeps its last good state for later update sets.
LocalCharts findLocalCharts(std::span<const std::filesystem::path> inputs, const std::filesystem::path& cacheDirectory,
                            std::stop_token stop = {});

// Discover loose .000 cells and ZIP members, including archives in directories.
// Invalid sources are reported alongside available cells. Cells temporarily
// denied preparation memory are queued for retry.
ChartInventory discoverLocalChartInventory(std::span<const std::filesystem::path> inputs,
                                           const std::filesystem::path& cacheDirectory,
                                           std::stop_token stop = {}, const ResourceManager* resources = nullptr);

enum class InventoryRetry { idle, deferred, added, failed };

// Retry the next deferred base cell without rescanning directories or archives.
// If admission is still blocked, let other deferred cells try next.
InventoryRetry retryLocalChartInventory(ChartInventory& inventory, const std::filesystem::path& cacheDirectory,
                                        std::stop_token stop, const ResourceManager* resources);

} // namespace chart
