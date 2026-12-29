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
// over the chart takes the question. The answer is on the chart and in a list
// beside it. Choosing an object in one also shows it in the other. The list can
// fold to a small card of the chosen object.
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
        Bounds free;       // Of the chart, apart from what this class puts there.
        double bottom{};   // The list and the card end here.
        bool allow{true};  // The answer may show on the chart.
        bool list{true};   // Nothing else needs the room of the list.
        bool touch{true};  // Offer keys on the screen at once.
        bool feet{};
    };

    [[nodiscard]] bool open() const;    // The page covers the chart.
    [[nodiscard]] double height() const; // What the list or the card takes at the bottom.
    [[nodiscard]] Bounds panel() const;  // The list at the side, if it is there.
    void show();
    void clear(); // Also takes the answer off the chart.

    [[nodiscard]] bool waiting() const;
    // Takes up an answer. Returns whether the page needs another frame.
    [[nodiscard]] bool tick();
    [[nodiscard]] bool handle(const SDL_Event& event, Point size);
    // A tap on one of the objects on the chart. It follows every event that the
    // chart may use, and leaves drags and pinches to it.
    [[nodiscard]] bool tap(const SDL_Event& event, Point size, bool busy);
    [[nodiscard]] bool covers(Point position) const; // With such an object.
    void layout(const Frame& frame);
    void draw(chart_api::chart::ScreenCanvas& canvas);

    // Where the chart should go to show the answer or the chosen object.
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
