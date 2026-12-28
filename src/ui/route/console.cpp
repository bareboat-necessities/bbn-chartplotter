#include "../../ui_widgets/panel_colors.hpp"
#include "planner.hpp"
namespace chart::app {
using ui::isolate;
using ui::tr;
using namespace std::chrono;

void RoutePlanner::console(widgets::OverlayPainter &paint, Bounds box, bool narrow) const {
    const auto &s = *live;
    auto [base, edge, key, ink] = widgets::panelColors(frame.palette);
    auto accent = frame.palette == ChartPalette::night ? color(242, 150, 85) : color(135, 226, 209);
    auto text = [&](double x, double y, double w, std::string str, double size, auto tint) {
        paint.text({box.west + x, box.south + y}, std::move(str), w, size, tint, 107, true);
    };
    auto clock = [&](std::optional<api::UtcTime> t) {
        if (!t)
            return std::string("—");
        auto diff = floor<days>(*t) - floor<days>(s.calculated);
        auto time = std::format("{:%H:%M}", floor<minutes>(*t));
        if (diff.count())
            time += std::format(" {:+}d", diff.count());
        return isolate(time);
    };
    auto duration = [](std::optional<seconds> t) {
        return t ? isolate(std::format("{} min", ceil<minutes>(*t).count())) : std::string("—");
    };
    auto range = [](auto value) { return value ? isolate(MeasureTool::distanceText(*value)) : std::string("—"); };
    double w = box.east - box.west;
    auto status = s.completed                                 ? "Complete"
                  : !s.distanceMeters                         ? "Fix lost"
                  : s.suspended                               ? "Paused"
                  : s.missed                                  ? "Missed"
                  : s.offTrack                                ? "Off track"
                  : s.arrived                                 ? "Arrived"
                  : s.validity != api::RouteValidity::current ? "Recheck passage"
                  : !s.reason.empty()                         ? s.reason.c_str()
                                                              : "Tracking";
    paint.add(OverlayAnnotation{{box.west + 17, box.south + 11},
                                s.completed        ? "check-google"
                                : s.distanceMeters ? "sensor-gps-full"
                                                   : "satellite-off",
                                false,
                                0,
                                OverlayAnnotation::Style::openBridge},
              {accent, 0, 1, 20}, 107);
    text(31, 11, w * .42 - 32, std::format("{}/{}  {}", s.leg + 1, s.legCount, s.target), 14, ink);
    text(w * .42, 11, w * .40, tr(status), 13, accent);
    text(w * .84, 11, w * .16 - 4, "UTC", 12, ink);
    text(10, 33, 34, "XTE", 12, ink);
    double scale = narrow ? 75 : 130;
    double center = 46 + scale / 2;
    for (int i = -4; i <= 4; ++i) {
        double x = box.west + center + i * scale / 8, y = box.south + 33;
        double half = i == 0 ? 8 : 4;
        paint.box({x - 1, y - half, x + 1, y + half}, {edge, i ? edge : ink, 0}, 106);
    }
    if (s.crossTrackMeters) {
        double x = box.west + center + std::clamp(*s.crossTrackMeters / 25., -1., 1.) * scale / 2, y = box.south + 33;
        paint.box({x - 4, y - 5, x + 4, y + 5}, {base, accent, 1}, 107, 4);
    }
    auto side = s.side == api::TrackSide::starboard ? tr("Starboard")
                : s.side == api::TrackSide::port    ? tr("Port")
                                                    : "";
    text(50 + scale, 33, narrow ? w * .59 - 129 : 180,
         s.crossTrackMeters ? isolate(std::format("{:+.0f} m", *s.crossTrackMeters)) + " " + side : "—", 13, accent);
    if (!narrow)
        text(w * .5, 33, w * .22, tr("Remaining") + " " + range(s.remainingMeters), 13, ink);
    text(w * (narrow ? .59 : .74), 33, w * (narrow ? .4 : .25), tr("Plan") + " " + clock(s.plannedArrival), 13, ink);
    int columns = narrow ? 3 : 6;
    double stride = w / columns;
    auto field = [&](int i, std::string label, std::string value) {
        auto x = stride * (i % columns), y = 54. + (i / columns) * 34;
        if (i % columns)
            paint.box({box.west + x, box.south + y - 5, box.west + x + 1, box.south + y + 22}, {edge, edge, 0}, 105);
        text(x + 9, y, stride - 14, label, 11, ink);
        text(x + 9, y + 16, stride - 14, value, 15, i == 5 ? accent : ink);
    };
    field(0, "BRG", s.bearingTrue ? isolate(MeasureTool::bearingText(*s.bearingTrue) + "T") : "—");
    field(1, "DTW", range(s.distanceMeters));
    field(2, "VMG", s.velocityMadeGoodKnots ? isolate(std::format("{:.1f} kn", *s.velocityMadeGoodKnots)) : "—");
    field(3, "TTG · " + s.target, duration(s.waypointTtg));
    field(4, "ETA · " + s.target, clock(s.waypointEta));
    field(5, "ETA · " + s.destination, clock(s.destinationEta));
    if (page == Page::summary) {
        auto row = narrow ? 124. : 91.;
        auto info = range(s.remainingMeters) + "  " + (s.progress ? std::format("{:.0f}%", *s.progress * 100) : "—") +
                    "  TTG " + duration(s.destinationTtg);
        if (s.scheduleDifference)
            info += std::format("  Δ {:+} min", round<minutes>(*s.scheduleDifference).count());
        if (s.holdRemaining)
            info += "  " + duration(s.holdRemaining);
        text(10, row, w - 20, info, 13, accent);
        auto limits = s.destinationEta ? tr("VMG + plan") : tr("Plan") + " " + clock(s.plannedArrival);
        if (s.nextCourseTrue)
            limits += std::format("   {} {:.0f}°T", *s.courseChange < 0 ? "↶" : "↷", *s.nextCourseTrue);
        if (s.minimumUnderKeelClearanceMeters)
            limits += std::format("   UKC {:.1f} m", *s.minimumUnderKeelClearanceMeters);
        if (s.minimumOverheadClearanceMeters)
            limits += std::format("   ↕ {:.1f} m", *s.minimumOverheadClearanceMeters);
        if (!s.operations.empty())
            limits += "   " + s.operations.front();
        text(10, row + 21, w - 20, notice.empty() ? limits : notice, 13, ink);
        std::string data;
        if (s.desiredTrackTrue)
            data = "DTK " + MeasureTool::bearingText(*s.desiredTrackTrue) + "T";
        if (s.alongTrackKnots)
            data += std::format("  {:+.1f} kn", *s.alongTrackKnots);
        if (s.accuracyMeters)
            data += std::format("  GPS ±{:.0f} m", *s.accuracyMeters);
        if (s.distanceMeters)
            data += std::format("  {:.1f} s", s.age.count());
        if (s.smoothedWaypointEta)
            data += "  ETA ≈ " + clock(s.smoothedWaypointEta);
        text(10, row + 42, w - 20, data, 12, ink);
    }
}
} // namespace chart::app
