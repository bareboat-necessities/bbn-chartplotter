/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include <chart_api/chart/widgets/overlay_painter.hpp>
#include <chart_api/chart/coordinates.hpp>
#include <chart_api/chart/engine.hpp>
#include <chart_api/chart/fix.hpp>
#include <chart_api/chart/panels.hpp>

#include <chrono>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

namespace chart::app {

// A vessel that keeps its speed along a line and starts over at the end.
class DemoTrack {
public:
    using Seconds = std::chrono::duration<double>;
    struct Motion {
        GeoPoint position;
        double course{}, metresPerSecond{};
        std::size_t next{}; // The point at the end of this leg.
    };

    DemoTrack(std::vector<GeoPoint> points, double knots, double startNauticalMiles = 0);
    [[nodiscard]] Motion at(Seconds) const;
    // The line sailed so far, from the oldest position. It ends at the vessel.
    [[nodiscard]] std::vector<GeoPoint> wake(Seconds, double metres) const;
    [[nodiscard]] Seconds duration() const { return Seconds(length_ / speed_); }
    [[nodiscard]] std::span<const GeoPoint> points() const { return points_; }
    [[nodiscard]] double knots() const;

private:
    // Rounds each corner over this distance to both sides.
    static constexpr double turn = 220;

    [[nodiscard]] double travelled(Seconds) const;
    [[nodiscard]] GeoPoint along(double metres) const;
    [[nodiscard]] GeoPoint rounded(double metres, double reach) const;

    std::vector<GeoPoint> points_;
    std::vector<double> distances_, bearings_;
    double speed_, start_, length_{};
};

struct DemoVessel {
    std::string_view name;
    DemoTrack track;
};

// From Juan de Fuca Strait across the shipping lanes to Friday Harbor. The lines
// keep to deep water on the NOAA charts as well as on the bundled coastline.
struct DemoPassage {
    // Real speeds would hardly move anything on the screen.
    static constexpr double acceleration = 30;
    // West, south, east, north.
    static constexpr double area[]{-123.25, 48.285, -122.80, 48.575};

    DemoPassage();
    DemoTrack boat;
    std::vector<DemoVessel> traffic;
};

// Feeds the viewer a simulated position and draws the traffic, the route and the
// range rings over the chart. Use it on the render thread.
class PassageDemo {
public:
    // A still scene is the same in every frame, for pictures.
    explicit PassageDemo(bool still);
    [[nodiscard]] navigation::NavigationState* feed() { return &feed_; }
    void advance();
    // A bare chart has no names of its own.
    void draw(chart_api::chart::Engine&, const UiFrame&, bool bare);

private:
    using Clock = std::chrono::steady_clock;

    DemoPassage passage_;
    navigation::NavigationState feed_;
    const bool still_;
    const Clock::time_point started_{Clock::now()};
    std::optional<DemoTrack::Seconds> time_;
    widgets::OverlayBlock overlays_{OverlayId{1} << 43};
};

} // namespace chart::app
