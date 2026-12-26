/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "core/navigation.hpp"
#include "navigation/state.hpp"
#include "app/viewer_options.hpp"
#include "charts/cache.hpp"
#include "ui/magnification.hpp"

#include <iostream>

namespace chart::app {

void show(const Options& options, chart::WorkerPool& preparation, navigation::NavigationState* feed = nullptr);
void showOverlayDemo(const Options& options);
void reportResources(const chart::ResourceManager& resources, const chart::WorkerPool& preparation);

struct ChartStats {
    std::size_t cells{};
    std::size_t rasterCharts{};
    std::size_t batches{};
    std::size_t triangles{};

    void add(const chart::Chart& entry) {
        if (entry.rasterPage) {
            ++rasterCharts;
            return;
        }
        ++cells;
        if (entry.geometryCounts) {
            batches += entry.geometryCounts->tiles;
            triangles += entry.geometryCounts->triangles;
            return;
        }
        batches += entry.tiles.size();
        for (const auto& tile : entry.tiles) {
            triangles += tile.vertices.size() / 3;
        }
    }

    void print() const {
        if (cells || !rasterCharts) {
            std::cout << "Ready with " << cells << " ENC cell(s), " << batches
                      << " render batches and " << triangles << " triangles" << std::endl;
        }
        if (rasterCharts) std::cout << "Ready with " << rasterCharts << " raster chart(s)" << std::endl;
    }
};

struct RasterViewport {
    chart::Bounds bounds;
    std::uint32_t width;
    std::uint32_t height;
    unsigned dpi;
};

// The enlargement is what the user asked for. A dense display that scales the
// window by itself must not change the density of NOAA's image, because the view
// then still covers the same area.
RasterViewport rasterViewport(chart::View view, Point logical, int drawableWidth, int drawableHeight,
                              double enlargement = 1);
Magnification startupMagnification(const Options& options, const Magnification& saved);
chart::Bounds initialBounds(const std::optional<chart::NoaaArea>& area);
bool hasSources(const chart::ChartSources& sources);
std::string defaultCell(const chart::ChartSources& sources, bool recoverOffline);
double depth(std::string_view input, std::string_view option);

// Main-thread startup values. The camera is fitted between cache discovery
// and source selection, so neither step needs a window or a Vulkan device.
struct StartupPlan {
    ChartSources sources;
    std::optional<NoaaSession> saved;
    std::optional<View> savedHome;
    std::optional<NoaaArea> requestedView;
    bool batchMode{};
    bool coastlineSnapshot{};
    bool nativeSession{};
    bool resume{};
    bool cachedCatalog{};
    bool optionalNauticalCoverage{};
    bool followViewport{};
    bool expectInitialCharts{};
};

StartupPlan resolveStartup(const Options& options);
// True when the fitted start shows raster charts. The print of a scanned sheet
// only grows when the sheet is drawn at a larger scale. NOAA's image can have
// larger symbols, but over the same area its server then leaves out buoys,
// lights and soundings.
[[nodiscard]] bool startsOnRasterCharts(const Options& options, const ChartSources& sources,
                                        const std::optional<NoaaArea>& requestedView, View fitted, Point logicalSize);
void selectStartupCharts(StartupPlan& plan, const Options& options, View camera, Point logicalSize,
                         double metresPerDrawablePixel, double symbolMargin = chartSymbolMarginPixels);

} // namespace chart::app
