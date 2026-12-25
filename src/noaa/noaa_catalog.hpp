/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "core/navigation.hpp"
#include "charts/chart_viewport.hpp"
#include "charts/chart_inventory.hpp"
#include "charts/inventory_store.hpp"

#include <filesystem>
#include <optional>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace chart {

using NoaaArea = ChartArea;
using NoaaViewport = ChartViewport;
using NoaaViewSelection = ChartViewSelection;
using NoaaMotion = ChartMotion;

NoaaArea parseNoaaArea(std::string_view coordinates, std::string_view option = "--area");
std::vector<std::string> noaaCellsForArea(const NoaaArea& area, const std::filesystem::path& cacheDir,
                                         bool refresh, bool offline, std::stop_token stop = {});
// Charts are read this far beyond the view, for symbols that reach into it.
NoaaViewport noaaViewport(View view, Point logicalSize, double symbolMargin = chartSymbolMarginPixels);
// Charts by display scale and coverage, the same way online and offline:
// every chart of the preferred bands, then finer charts where those leave a
// visible gap. Offline, only cached charts are candidates.
std::vector<std::string> noaaCellsForViewport(const NoaaViewport& viewport, const std::filesystem::path& cacheDir,
                                             bool refresh, bool offline, std::stop_token stop = {});
// Select viewport cells and additional coverage within a radius of its center.
// Nearby cells come nearest first, with cells ahead of the motion and in the
// band the view is zooming toward ranked closer.
// Unavailable cells (recent failures) are not selected; other charts cover
// their area where possible, and remaining gaps are reported.
NoaaViewSelection noaaCellsForViewportAndNearby(const NoaaViewport& viewport,
                                                const std::filesystem::path& cacheDir,
                                                bool refresh, bool offline, std::stop_token stop = {},
                                                unsigned prefetchNm = 200, NoaaMotion motion = {},
                                                std::span<const std::string> unavailable = {});

// Share the scale, coverage and prediction rules across local and NOAA sources.
NoaaViewSelection chartCellsForViewportAndNearby(const NoaaViewport& viewport,
                                                 std::span<const ChartInventoryCell> local,
                                                 const std::filesystem::path& cacheDir,
                                                 bool includeNoaa, bool refresh, bool offline,
                                                 std::stop_token stop = {}, unsigned prefetchNm = 200,
                                                 NoaaMotion motion = {},
                                                 std::span<const std::string> unavailable = {});

// Rank an already filtered set of speculative cells, without inventory IO.
std::vector<std::string> rankChartReadAhead(const ChartViewport&, std::span<const ChartInventoryCell>,
                                            unsigned radiusNm, ChartMotion, std::stop_token);

// Every active marine ENC, once per cell regardless of coverage polygons.
std::vector<std::string> allNoaaCells(const std::filesystem::path& cacheDir, bool refresh, bool offline,
                                      std::stop_token stop = {});

// Select every advertised scale band whose coverage meets the radius. Offline
// selection still includes missing archives so the caller can report them.
std::vector<std::string> chartCellsWithinRadius(Point longitudeLatitude, double radiusNm,
    std::span<const ChartInventoryCell> regional, const std::filesystem::path& cacheDir,
    bool includeNoaa, bool refresh, bool offline, std::stop_token stop = {});

// Read published coverage for locally downloaded archives without opening a
// network connection or updating the installed inventory.
std::vector<InventoryRevision> cachedNoaaChartFootprints(const std::filesystem::path& cacheDir,
                                                         std::stop_token stop = {});

} // namespace chart
