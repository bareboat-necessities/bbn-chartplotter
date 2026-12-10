/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "core/chart.hpp"
#include "charts/chart_inventory.hpp"

#include <filesystem>
#include <optional>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace chart {

// Longitude and latitude in degrees. West greater than east crosses the antimeridian.
struct NoaaArea {
    double west;
    double south;
    double east;
    double north;

    bool operator==(const NoaaArea&) const = default;
};

struct NoaaViewport {
    NoaaArea area;
    unsigned maxUsageBand;
    std::optional<std::pair<double, double>> center{}; // Longitude and latitude in degrees.
    std::optional<View> view{}; // Orders visible cells from the middle of the screen outward.
    std::optional<ChartPageRequest> meshViewport{};

    bool operator==(const NoaaViewport&) const = default;
};

struct NoaaViewSelection {
    // Every chart the view needs, nearest the middle of the screen first.
    std::vector<std::string> visible;
    std::vector<std::string> nearby;
    // Bands up to this one are preferred; finer visible charts fill gaps.
    unsigned targetBand{};
    // Charts that would cover part of the view but cannot be loaded now.
    std::vector<std::string> unavailable;
    // More charts were needed than one view may load.
    bool truncated{};
};

NoaaArea parseNoaaArea(std::string_view coordinates);
std::vector<std::string> noaaCellsForArea(const NoaaArea& area, const std::filesystem::path& cacheDir,
                                         bool refresh, bool offline, std::stop_token stop = {});
NoaaViewport noaaViewport(View view, Point logicalSize);
// Charts by display scale and coverage, the same way online and offline:
// every chart of the preferred bands, then finer charts where those leave a
// visible gap. Offline, only cached charts are candidates.
std::vector<std::string> noaaCellsForViewport(const NoaaViewport& viewport, const std::filesystem::path& cacheDir,
                                             bool refresh, bool offline, std::stop_token stop = {});
// Recent movement of the view, used to rank nearby cells for prefetch.
struct NoaaMotion {
    double east{}; // Direction of travel over the ground, in any unit. Zero when still.
    double north{};
    int zoom{}; // Positive while zooming in, negative while zooming out.
};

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

std::vector<ChartInventoryCell> noaaChartInventory(const std::filesystem::path& cacheDir, bool refresh, bool offline,
                                                  std::stop_token stop = {});

} // namespace chart
