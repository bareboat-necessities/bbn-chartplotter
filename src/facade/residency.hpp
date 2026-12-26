#pragma once
#include "facade/runtime/background_loader.hpp"
#include "render/renderer.hpp"
#include "terrain/terrain_canvas.hpp"
#include <list>

namespace chart {
using Residents = std::list<std::shared_ptr<const Chart>>;
using CoverageLimits = std::map<std::string, std::string, std::less<>>;
inline void presentPlan(BackgroundLoader& loader, ChartActivation& activation, Renderer& renderer,
                        const Residents& charts, TerrainCanvas* terrain) {
    loader.protectDisplayedCharts(activation.plan().charts);
    const auto drawOrder = activation.plan().drawOrder();
    renderer.setActiveCharts(drawOrder);
    if (terrain) {
        std::vector<std::shared_ptr<const chart::Chart>> terrainCharts;
        terrainCharts.reserve(drawOrder.size());
        for (const auto* active : drawOrder) {
            if (active->rasterPage)
                continue;
            const auto owner =
                std::ranges::find_if(charts, [active](const auto& item) { return item.get() == active; });
            if (owner != charts.end())
                terrainCharts.push_back(*owner);
        }
        terrain->setCharts(terrainCharts);
    }
}
inline void applyResidents(LoadUpdate& update, Residents& charts, Renderer& renderer, ChartActivation& activation,
                           std::vector<Bounds>& bounds, bool rememberBounds, std::optional<Point>& stackCenter,
                           CoverageLimits& coverageLimits, bool& planStale) {
    for (const auto& cell : update.retiredCells) {
        const auto old = std::ranges::find(charts, cell, [](const auto& entry) { return entry->id(); });
        if (old != charts.end()) {
            renderer.removeChart(**old);
            activation.removeResident(**old);
            charts.erase(old);
            planStale = true;
        }
    }
    for (auto& entry : update.charts) {
        if (rememberBounds)
            bounds.push_back(entry.bounds);
        const auto& added = charts.emplace_back(std::make_shared<const chart::Chart>(std::move(entry)));
        renderer.addChart(added);
        activation.addResident(*added);
        planStale = true;
    }
    if (update.desired) {
        coverageLimits.clear();
        const auto camera = update.desired->camera;
        if (activation.setDesired(std::move(*update.desired))) {
            if (camera)
                stackCenter = camera->center;
            planStale = true;
        }
    }
    for (auto& [cell, reason] : update.resourceLimits)
        coverageLimits.insert_or_assign(cell, std::move(reason));
    for (const auto& [cell, generation] : update.failedCells) {
        activation.markFailed(cell, generation);
        planStale = true;
    }
    for (const auto& [cell, generation] : update.resourceLimitedCells) {
        activation.markResourceLimited(cell, generation);
        planStale = true;
    }
}
} // namespace chart
