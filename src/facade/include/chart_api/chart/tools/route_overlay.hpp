#pragma once
#include <chart_api/chart/tools/measure_tool.hpp>
#include <chart_api/chart/chartplotter.hpp>
#include <chart_api/chart/coordinates.hpp>
#include <chart_api/chart/presentation.hpp>
#include <chart_api/chart/routing.hpp>

namespace chart::app {
namespace api = chart_api::chart;

// Chart geometry and hit testing shared by GPX previews and interactive hosts.
class RouteOverlay {
    static constexpr api::OverlayId base = 1ULL << 46;
    std::size_t count{};

  public:
    using Position = api::GeoPosition;
    MeasureTool::Frame frame;
    GeodesicView geodesics;
    Point screen(Position) const;
    Position position(Point) const;
    std::vector<OverlayScreenPath> screenLeg(Position, Position) const;
    void preview(api::Engine &, const std::filesystem::path &);
    struct Display {
        std::size_t selected{};
        const api::RouteNavigationState *live{};
        bool visible{true}, proposal{}, repair{}, preview{};
        std::string message{};
    };
    void drawRoute(api::Engine &, std::span<const Position>, const api::RoutingResult *, Display);
    void waypoints(widgets::OverlayPainter &, Bounds panel, const api::RouteDraft &,
                   std::span<const api::RoutePoint> marks, std::uint32_t accent) const;
    Bounds handleGrip(widgets::OverlayPainter &, Bounds panel, std::span<const Position> points,
                      bool leg, std::size_t index, Point anchor, std::optional<Position> dragPoint,
                      std::uint32_t accent) const;
};
} // namespace chart::app

namespace chart_api::chart { using ::chart::app::RouteOverlay; }
