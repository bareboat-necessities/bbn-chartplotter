/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include <chart_api/chart/palette.hpp>
#include <chart_api/chart/drawing.hpp>
#include "status_content.hpp"
#include <chart_api/chart/widgets/pointer.hpp>

#include <optional>
#include <span>
#include <utility>

namespace chart::app {

class StatusBar {
public:
    [[nodiscard]] bool enabled() const { return enabled_; }
    [[nodiscard]] double height() const { return height_; }
    [[nodiscard]] bool expanded() const { return page_ != 0; }
    [[nodiscard]] const StatusContent& content() const { return content_; }

    bool takePackRequest() { return std::exchange(packRequest_, false); }
    bool handle(const SDL_Event& event);
    // Empty content suppresses the bar in batch mode. The editor is transient
    // and remains usable even when the user has switched the bar off.
    std::optional<OverlayBatch> draw(Point size, ChartPalette palette, StatusContent content);
    void presented(std::span<const OverlayId> unavailable);
    OverlayBatch reject();

private:
    void advance();
    OverlayBatch clear();

    struct Press {
        Point start;
        std::optional<widgets::Finger> finger{};
        bool cancelled{};
    };
    std::optional<Press> press_;
    StatusContent content_;
    Point size_{};
    ChartPalette palette_{};
    double height_{};
    std::size_t page_{}, pages_{};
    std::vector<DynamicOverlay> rendered_;
    bool packRequest_{};
    bool enabled_{true}, ready_{}, redraw_{};
};

} // namespace chart::app
