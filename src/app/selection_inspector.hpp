/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "render/renderer.hpp"

#include <utility>

namespace chart {

class SelectionInspector {
public:
    SelectionInspector(double tolerance, std::shared_ptr<ResourceManager> resources)
        : tolerance_(tolerance), resources_(std::move(resources)) {}

    void select(Renderer& renderer, Point logical, bool terrainProbe = false);
    void next(Renderer& renderer);
    void toggleTerrain(Renderer& renderer);
    [[nodiscard]] const std::string& label() const { return label_; }

private:
    void describe(Renderer& renderer);
    void highlight(Renderer& renderer, OverlayGeometry geometry, OverlayDepth placement = OverlayDepth::seaLevel);

    double tolerance_;
    std::shared_ptr<ResourceManager> resources_;
    PresentedPick selection_;
    std::optional<Point> previousPosition_;
    std::size_t index_{};
    bool terrain_{};
    bool terrainSelected_{};
    std::string label_;
};

} // namespace chart
