/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once
#include <chart_api/chart/inspector.hpp>


#include <chart_api/chart/map_types.hpp>
#include <chart_api/chart/drawing.hpp>
#include <chart_api/chart/widgets/overlay_painter.hpp>

#include <chrono>
#include <limits>
#include <optional>
#include <vector>

union SDL_Event;

namespace chart {


using SelectionInspector=chart_api::chart::Inspector;

enum class CrosshairButton { none, inspect, next, previousPage, nextPage, close };

struct CrosshairLayout {
    Point size;
    Point center;
    double bottom;
    Bounds inspect;
    Bounds next;
    Bounds panel;
    Bounds previousPage;
    Bounds nextPage;
    Bounds close;
    std::size_t columns{};
    std::size_t rows{};

    explicit CrosshairLayout(Point viewport, double bottomInset = 0);
    [[nodiscard]] bool detailsCoverToolbar() const { return bottom < 160; }
    [[nodiscard]] CrosshairButton hit(Point position, bool detailsOpen) const;
    [[nodiscard]] bool blocks(Point position, bool detailsOpen) const;
};

struct CrosshairPointerResult {
    bool consumed{};
    CrosshairButton activated{CrosshairButton::none};
};

class CrosshairPointer {
public:
    CrosshairPointerResult handle(const SDL_Event& event, const CrosshairLayout& layout, bool detailsOpen,
                                  bool controlsReady = true);
    // Cancel the action without releasing a captured mouse/finger sequence.
    void cancelActivation() { pressed_ = CrosshairButton::none; }
    void reset();
private:
    std::vector<std::pair<std::int64_t, std::int64_t>> fingers_;
    bool mouse_{};
    Point down_;
    CrosshairButton pressed_{CrosshairButton::none};
};

class TouchCrosshair {
public:
    explicit TouchCrosshair(bool enabled) : enabled_(enabled), pending_(enabled) {}
    [[nodiscard]] bool enabled() const { return enabled_; }
    // A multi-line safety error can temporarily need the entire toolbar area.
    [[nodiscard]] bool visible() const { return enabled_ && (!bottomInset_ || size_.y - bottomInset_ >= 102); }
    [[nodiscard]] bool detailsOpen() const { return enabled_ && detailsOpen_; }
    [[nodiscard]] bool controlsReady() const { return enabled_ && controlsReady_; }
    [[nodiscard]] bool waiting() const { return visible() && (pending_ || !controlsReady_); }
    void setViewport(Point size, double bottomInset = 0);
    void cancelGesture() { pointer_.reset(); deferred_ = CrosshairButton::none; }
    // Called for a new chart view or streamed content. A gesture closes old details.
    void invalidate(chart_api::chart::Presentation& renderer, SelectionInspector& inspector, bool moved);
    // UI events consume their complete pointer sequence before chart navigation sees it.
    bool handle(const SDL_Event& event, chart_api::chart::Presentation& renderer, SelectionInspector& inspector);
    // Called only after a successful presentation; picks match what is on the screen.
    bool presented(chart_api::chart::Presentation& renderer, SelectionInspector& inspector);
    void draw(chart_api::chart::Presentation& renderer, const SelectionInspector& inspector);
    void refreshInspection() { redraw_ = true; }

private:
    void activate(CrosshairButton button, chart_api::chart::Presentation& renderer, SelectionInspector& inspector);
    bool enabled_{};
    bool pending_{};
    bool havePresented_{};
    bool controlsReady_{};
    bool detailsOpen_{};
    bool redraw_{true};
    Point size_{1280, 800};
    double bottomInset_{};
    std::chrono::steady_clock::time_point readyAt_{};
    CrosshairPointer pointer_;
    CrosshairButton deferred_{CrosshairButton::none};
    std::size_t page_{};
    std::size_t pages_{1};
    widgets::OverlayBlock overlays_{std::numeric_limits<OverlayId>::max() - 1000};
};

} // namespace chart
