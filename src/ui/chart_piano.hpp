/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include <chart_api/chart/chart_stack.hpp>
#include <chart_api/chart/palette.hpp>
#include <chart_api/chart/drawing.hpp>
#include <chart_api/chart/widgets/overlay_painter.hpp>
#include <chart_api/chart/widgets/pointer.hpp>

#include <SDL.h>

#include <algorithm>
#include <limits>

namespace chart {

// Logical pixels. Hit regions are generated with the corresponding overlays.
class ChartPiano {
public:
    struct Input {
        bool consumed{};
        std::uint32_t scale{}; // Nonzero only for explicit chart selection.
    };

    [[nodiscard]] const std::shared_ptr<const ChartQuilt>& quilt() const { return quilt_; }
    [[nodiscard]] bool enabled() const { return enabled_; }
    [[nodiscard]] double height() const { return visible_ ? 56 : 0; }
    // A manual zoom or departure from this cell resumes automatic selection.
    bool releaseReference();
    void setStack(std::vector<ChartStackEntry> stack, const chart_api::chart::StackSummary& plan, Point center = {});
    [[nodiscard]] bool current(Point center) const { return center == center_; }
    [[nodiscard]] const ChartStackEntry* centerChart(Point center) const {
        return current(center) && !top_.empty() ? find(top_) : nullptr;
    }
    // The lookup lags the camera while it pans or zooms. Until it catches up,
    // name the last center chart if the camera is still within its bounds, so that
    // the status bar does not change back and forth with every step.
    [[nodiscard]] const ChartStackEntry* statusChart(Point center) const;
    // A sheet can cover the center while its geometry is being replaced.
    // A stale nonempty stack says nothing about the new camera.
    [[nodiscard]] bool missingCoverage(Point center) const {
        return keys_.empty() || (current(center) && std::ranges::none_of(keys_, &ChartStackEntry::available));
    }
    void layout(Point size, double bottomInset, ChartPalette palette, bool allow);
    // Words the hints for a finger.
    void setTouch(bool touch);
    void cancel();
    // Keep the last keys painted during a lookup, but never select a chart
    // from the previous camera center.
    Input handle(const SDL_Event& event, Point center = {});

    struct Drawing {
        OverlayBatch ui;
        OverlayBatch coverage;
    };
    std::optional<Drawing> draw();
    void presented(std::span<const OverlayId> unavailable);

private:
    enum class Action { none, reset, previous, next, key, use, single, visibility };
    struct Target {
        Action action{};
        std::string id{};
        bool operator==(const Target&) const = default;
    };
    struct Button {
        Bounds area;
        Target target;
    };
    struct Press {
        Target target;
        Point start;
        Uint32 time;
        std::optional<widgets::Finger> finger;
        Uint8 mouseButton;
        bool moved{};
    };

    [[nodiscard]] const ChartStackEntry* find(const std::string& id) const;
    [[nodiscard]] Target hit(Point p) const;
    void page(bool forward);
    Input activate(const Target& target, bool details);

    std::shared_ptr<const ChartQuilt> quilt_ = std::make_shared<ChartQuilt>();
    std::vector<ChartStackEntry> keys_;
    std::string top_, hover_, menu_;
    std::optional<Press> press_;
    std::vector<Button> buttons_;
    widgets::OverlayBlock overlays_{std::numeric_limits<OverlayId>::max() - 3000};
    Point center_{}; // Camera that supplied the displayed keys.
    Point size_{};
    Bounds strip_{};
    double bottom_{};
    std::size_t first_{}, capacity_{1};
    ChartPalette palette_{ChartPalette::day};
    bool enabled_{true}, visible_{}, redraw_{}, ready_{}, previewVisible_{}, touch_{};
};

} // namespace chart
