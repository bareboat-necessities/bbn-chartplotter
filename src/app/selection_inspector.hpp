/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "render/renderer.hpp"

#include <functional>

#ifdef BBN_HAS_FEATURE_DATABASE
#include "charts/feature_inspection.hpp"
#endif

namespace chart {

class WorkerPool;

class SelectionInspector {
public:
    SelectionInspector(double tolerance, std::shared_ptr<ResourceManager> resources, WorkerPool* workers = nullptr,
        std::function<void()> wake = {}, bool profile = false);

    void select(Renderer& renderer, Point logical, bool terrainProbe = false);
    bool track(Renderer& renderer, Point logical);
    void inspect(Renderer& renderer);
    void next(Renderer& renderer, bool full = true);
    void toggleTerrain(Renderer& renderer);
    void clear(Renderer& renderer);
    bool moreAssociations();
    [[nodiscard]] bool hasMoreAssociations() const;
    [[nodiscard]] bool update(Renderer& renderer);
    [[nodiscard]] const std::string& label() const { return label_; }
    [[nodiscard]] const std::string& details() const { return details_; }
    [[nodiscard]] std::size_t count() const { return selection_.overlays.size() + selection_.chartFeatures.size(); }

private:
    void describe(Renderer& renderer, bool full = true);
    void refreshDetails();
    void cancelInspection();
    void highlight(Renderer& renderer, OverlayGeometry geometry, OverlayDepth placement = OverlayDepth::seaLevel);

    double tolerance_;
    PresentedPick selection_;
    std::optional<Point> previousPosition_;
    std::size_t index_{};
    bool terrain_{};
    bool terrainSelected_{};
    std::string label_;
    std::string details_;
#ifdef BBN_HAS_FEATURE_DATABASE
    std::shared_ptr<ResourceManager> resources_;
    ResourceReservation detailsCharge_;
    std::unique_ptr<FeatureInspector> inspection_;
    std::uint64_t requested_{};
    std::string selectionPosition_;
    std::string featureLabel_;
    std::shared_ptr<const InspectionResult> selectedRecord_;
    std::shared_ptr<const InspectionResult> associationPage_;
#endif
};

} // namespace chart
