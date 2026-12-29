/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include <chart_api/chart/coordinates.hpp>
#include <chart_api/chart/palette.hpp>
#include <chart_api/chart/presentation.hpp>
#include <chart_api/chart/queries.hpp>

#include <functional>
#include <memory>
#include <optional>
#include <stop_token>

union SDL_Event;

namespace chart::app {

// Finds charted objects by what they are or by name, the nearest first. A page
// over the chart takes the question and lists the answers. The chosen object
// gets a pin on the chart and a small card that leads to its neighbours and
// back to the list.
class ObjectSearch {
public:
    // Runs on a thread of the search, one call at a time.
    using Find = std::function<chart_api::chart::Result<chart_api::chart::FoundObjects>(
        const chart_api::chart::ObjectRequest&, std::stop_token)>;

    ObjectSearch();
    ~ObjectSearch();
    void connect(Find find);

    struct Frame {
        Point size;
        View view;
        ChartPalette palette{};
        std::optional<GeoPoint> boat;
        double bottom{}; // The card ends here.
        bool allow{true};  // The pin and the card may show.
        bool touch{true};  // Offer keys on the screen at once.
        bool feet{};
    };

    [[nodiscard]] bool open() const;    // The page covers the chart.
    [[nodiscard]] double height() const; // Of the card, with the gap below it.
    void show();
    void hide();
    void clear(); // Also forgets the object on the chart.

    [[nodiscard]] bool waiting() const;
    // Takes up an answer. Returns whether the page needs another frame.
    [[nodiscard]] bool tick();
    [[nodiscard]] bool handle(const SDL_Event& event, Point size);
    void layout(const Frame& frame);
    void draw(chart_api::chart::ScreenCanvas& canvas);

    // Where the chart should go for the object that was just chosen.
    struct Target {
        GeoPoint position;
        double metersPerPixel{};
    };
    [[nodiscard]] std::optional<Target> takeTarget();
    // The user wants to see which chart packs there are.
    [[nodiscard]] bool takePackRequest();

private:
    struct Panel;
    std::unique_ptr<Panel> panel_;
};

} // namespace chart::app
