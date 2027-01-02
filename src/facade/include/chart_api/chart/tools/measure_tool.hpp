/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include <chart_api/chart/distance.hpp>
#include <chart_api/chart/palette.hpp>
#include <chart_api/chart/drawing.hpp>
#include <chart_api/chart/widgets/overlay_painter.hpp>
#include <chart_api/chart/widgets/pointer.hpp>

#include <chart_api/chart/tools/geodesic_view.hpp>
#include <chart_api/chart/tools/route_gesture.hpp>

#include <limits>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace chart {

// Shortest WGS84 distance through points that stay fixed to the chart. Points
// move by grips held away from the exact position. Coordinates are logical
// pixels, and boxes run from north-west to south-east with south as the top.
class MeasureTool {
public:
    static constexpr std::size_t maximumPoints = 32;
    static constexpr double gripSize = route::gripSize;
    static constexpr double stemLength = route::stemLength;
    static constexpr double buttonSize = 48;

    struct Frame {
        Point size{};
        View view{};
        ChartPalette palette{ChartPalette::day};
        // The chart ends here. Below are the piano, a toolbar or the status bar.
        double bottom{};
        // Ruler button, or an invalid box where it does not fit.
        Bounds button{};
        // Panels that new points and grips keep clear of when possible.
        std::vector<Bounds> obstacles{};
        // False hides every control, for menus, snapshots and batch renders.
        bool allow{}, routes{};

        bool operator==(const Frame&) const = default;
    };
    struct Leg {
        GeoPoint from, to;
        Geodesic route;
        double constantHeadingMetres;
    };
    struct Grip {
        std::size_t point;
        Point position; // Exact position on the chart.
        Point center;
        std::size_t direction;

        bool operator==(const Grip&) const = default;
    };

    [[nodiscard]] bool open() const { return open_; }
    // Closing keeps the points. Reopening shows them if any is still in view.
    void setOpen(bool open);
    // Opens with a new measurement from this point to one beside it.
    void start(GeoPoint from);
    [[nodiscard]] std::span<const GeoPoint> points() const { return points_; }
    [[nodiscard]] std::size_t active() const { return active_; }
    [[nodiscard]] std::span<const Leg> legs() const { return legs_; }
    [[nodiscard]] double totalMetres() const;
    // Text rows of the panel, largest first.
    [[nodiscard]] std::span<const std::string> rows() const { return rows_; }

    // Geometry of the last layout, for hit tests and neighbouring controls.
    [[nodiscard]] double height() const { return panel_.valid() ? frame_.bottom - panel_.south : 0; }
    [[nodiscard]] Bounds panel() const { return panel_; }
    [[nodiscard]] Bounds button() const { return button_; }
    [[nodiscard]] std::span<const Grip> grips() const { return grips_; }
    enum class Action { none, grip, toggle, add, undo, clear, close, makeRoute };
    [[nodiscard]] Bounds control(Action action) const;

    // Once a frame. Applies the latest drag position and places new points.
    void layout(Frame frame);
    // The view converts a released grip. It may be newer than the last frame.
    bool handle(const SDL_Event& event, const View& view);
    // A press owns its pointer, and all others, until it is released.
    [[nodiscard]] bool capturing() const { return press_.has_value(); }
    bool takeRoute() { return std::exchange(makeRoute_, false); }
    void cancel() { press_.reset(); }

    struct Drawing {
        OverlayBatch ui;
        OverlayBatch chart;
    };
    std::optional<Drawing> draw();
    // The renderer had no room for these chart lines. The result removes what is
    // left of their legs, which may show an earlier route. Every draw retries.
    [[nodiscard]] OverlayBatch reject(std::span<const OverlayId> lines);
    // True asks for another frame, once, because removing a line can free the room it needs.
    bool presented(std::span<const OverlayId> unavailable);

    // Nautical miles, or whole metres below a tenth of one.
    [[nodiscard]] static std::string distanceText(double metres);
    [[nodiscard]] static std::string bearingText(double degrees);
    // A, B, ... Z, AA, AB and so on.
    [[nodiscard]] static std::string pointName(std::size_t index);

private:
    struct Target {
        Action action{};
        std::size_t point{};
        bool operator==(const Target&) const = default;
    };
    struct Press {
        Target target; // None once the press can no longer act.
        widgets::PointerOwner owner;
        Point start, position;
        Point gripped; // Point position on screen when the press began.
        bool moved{};
    };
    struct Control {
        Bounds area;
        Target target;
    };
    struct Painted {
        Frame frame;
        std::vector<GeoPoint> points;
        std::size_t active{};
        bool open{};
        std::optional<Target> pressed;
        chart_api::chart::DistanceUnit unit{};
        bool operator==(const Painted&) const = default;
    };

    [[nodiscard]] Target hit(Point position) const;
    void activate(Action action);
    void drag(const View& view);
    void neutralize();
    void append(GeoPoint point);
    [[nodiscard]] Bounds chartArea() const;
    [[nodiscard]] std::size_t gripDirection(Point position, std::optional<std::size_t> current) const;
    [[nodiscard]] bool gripFits(Point center, bool clear) const;
    [[nodiscard]] std::optional<GeoPoint> freeSpot(Point target) const;
    void placeGrips();
    void placePanel(std::size_t rows);
    void updateLegs();
    void updateRows();
    [[nodiscard]] OverlayBatch drawChart();
    [[nodiscard]] OverlayBatch drawControls();

    std::vector<GeoPoint> points_;
    std::size_t active_{};
    bool makeRoute_{}, open_{}, visible_{}, arrange_{}, started_{};
    std::vector<Leg> legs_;
    std::vector<std::string> rows_;

    Frame frame_;
    Bounds panel_, button_;
    double rowsTop_{}, rowsWidth_{};
    std::vector<Control> controls_;
    std::vector<Grip> grips_;
    std::optional<Press> press_;
    bool ready_{}, undrawn_{};
    bool rejected_{}, retrying_{}, retry_{};

    std::optional<Painted> painted_;
    // Chart lines and screen controls use separate layers, but keep distinct ids in one block.
    static constexpr auto firstPath = std::numeric_limits<OverlayId>::max() - 9000;
    widgets::OverlayBlock controlOverlays_{firstPath + 2 * maximumPoints};
    // Chart geometry stays valid while the view is inside the refined area at a similar scale.
    struct Path {
        std::optional<std::pair<GeoPoint, GeoPoint>> ends; // Empty when it needs a new polyline.
        bool shown{};
    };
    std::vector<Path> paths_;
    GeodesicView geodesics_;
    ChartPalette refinedPalette_{};
};

} // namespace chart

namespace chart_api::chart { using ::chart::MeasureTool; }
