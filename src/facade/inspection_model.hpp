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

class InspectorModel {
public:
    InspectorModel(double tolerance, std::shared_ptr<ResourceManager> resources, WorkerPool* workers = nullptr,
        std::function<void()> wake = {}, bool profile = false);

    // A finger covers what it points at. It reaches further than the mouse and
    // prefers the nearest symbol instead of the one painted last.
    void select(bbn::chart::Presentation& renderer, Point logical, bool finger = false);
    // The next tap starts with the first object, even at the same place on the screen.
    void viewMoved();
    bool track(bbn::chart::Presentation& renderer, Point logical);
    void inspect(bbn::chart::Presentation& renderer);
    void next(bbn::chart::Presentation& renderer, bool full = true);
    void clear(bbn::chart::Presentation& renderer);
    bool moreAssociations();
    [[nodiscard]] bool hasMoreAssociations() const;
    [[nodiscard]] bool update(bbn::chart::Presentation& renderer);
    [[nodiscard]] const std::string& label() const { return label_; }
    [[nodiscard]] const std::string& details() const { return details_; }
    [[nodiscard]] std::size_t count() const { return selection_.overlays.size() + selection_.chartFeatures.size(); }

    void retain(std::shared_ptr<WorkerPool> pool) { keepAlive_=std::move(pool); }
private:
    void describe(bbn::chart::Presentation& renderer, bool full = true);
    void refreshDetails();
    void cancelInspection();
    void highlight(bbn::chart::Presentation& renderer, OverlayGeometry geometry);

    double tolerance_;
    std::shared_ptr<WorkerPool> keepAlive_;
    PresentedPick selection_;
    std::optional<Point> previousPosition_;
    std::size_t index_{};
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
