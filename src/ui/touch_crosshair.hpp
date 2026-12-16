/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "core/chart.hpp"
#include "render/overlays.hpp"

#include <chrono>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

union SDL_Event;

namespace chart {

class Renderer;
class SelectionInspector;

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

struct CrosshairTextPage {
    std::vector<std::string> lines;
    std::size_t page{};
    std::size_t pages{1};
};

// UTF-8 boundaries and explicit line breaks are preserved. Only one page is allocated.
CrosshairTextPage crosshairTextPage(std::string_view text, std::size_t columns,
                                   std::size_t rows, std::size_t page);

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
    void invalidate(Renderer& renderer, SelectionInspector& inspector, bool moved);
    // UI events consume their complete pointer sequence before chart navigation sees it.
    bool handle(const SDL_Event& event, Renderer& renderer, SelectionInspector& inspector);
    // Called only after a successful presentation; picks match what is on the screen.
    bool presented(Renderer& renderer, SelectionInspector& inspector);
    void draw(Renderer& renderer, const SelectionInspector& inspector);
    void refreshInspection() { redraw_ = true; }

private:
    void activate(CrosshairButton button, Renderer& renderer, SelectionInspector& inspector);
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
    std::vector<OverlayId> overlays_;
};

} // namespace chart
