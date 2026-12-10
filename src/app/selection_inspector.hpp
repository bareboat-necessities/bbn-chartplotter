/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "render/renderer.hpp"
#include "scheduler/resource_manager.hpp"

#include <utility>

namespace chart {

class SelectionInspector {
public:
    SelectionInspector(double tolerance, std::shared_ptr<ResourceManager> resources)
        : tolerance_(tolerance), resources_(std::move(resources)) {}

    void select(Renderer& renderer, Point logical, bool terrainProbe = false);
    // Update from the presented frame without cycling, printing, or reading documents.
    bool track(Renderer& renderer, Point logical);
    void inspect(Renderer& renderer);
    void clear(Renderer& renderer);
    void next(Renderer& renderer, bool full = true);
    void toggleTerrain(Renderer& renderer);
    [[nodiscard]] const std::string& label() const { return label_; }
    [[nodiscard]] const std::string& details() const { return details_; }
    [[nodiscard]] std::size_t count() const { return selection_.overlays.size() + selection_.chartFeatures.size(); }

private:
    void describe(Renderer& renderer, bool full = true);
    void highlight(Renderer& renderer, OverlayGeometry geometry, OverlayDepth placement = OverlayDepth::seaLevel);

    double tolerance_;
    std::shared_ptr<ResourceManager> resources_;
    PresentedPick selection_;
    std::optional<Point> previousPosition_;
    std::size_t index_{};
    bool terrain_{};
    bool terrainSelected_{};
    std::string label_;
    ResourceReservation detailsCharge_;
    std::string details_;
};

} // namespace chart
