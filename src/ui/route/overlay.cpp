#include <chart_api/chart/tools/route_overlay.hpp>
#include <chart_api/chart/widgets/panel_colors.hpp>
#include <chart_api/chart/language.hpp>
#include <fstream>
#include <iostream>
#include <format>

namespace chart::app {
using ui::tr;
// Snapshot sessions only. Never infer eligibility from an exported
// file or load a persisted result as current evidence.
void RouteOverlay::preview(api::Engine &engine, const std::filesystem::path &file) {
    std::ifstream input(file, std::ios::binary | std::ios::ate);
    auto size = input.tellg();
    if (size < 0 || size > (8 << 20))
        throw std::runtime_error("Cannot open preview GPX");
    std::string xml(static_cast<size_t>(size), char{});
    if (!input.seekg(0).read(xml.data(), size))
        throw std::runtime_error("Truncated preview GPX");
    auto points = api::readRouteGpx(xml);
    if (!points)
        throw std::runtime_error(points.error().message);
    auto profile = engine.routing().effectiveProfile();
    if ((profile && profile.value().origin == api::ProfileOrigin::navigation) ||
        (!profile && profile.error().code == api::ErrorCode::unavailable))
        profile = engine.routing().profile("default");
    api::RouteEditor editor;
    if (!profile)
        throw std::runtime_error("Select a routing profile before taking a route snapshot");
    editor.replace(std::move(points).value()).value();
    api::RoutingRequest request;
    request.vessel = profile.value();
    request.dataPolicy = api::RoutingDataPolicy::localCacheOnly;
    auto outcome = engine.routing().validatePassage(editor.points(), request).waitForResult();
    if (!outcome)
        throw std::runtime_error(outcome.error().message);
    auto result = outcome.value();
    geodesics.update(engine.actions().view(), engine.actions().viewport());
    if (result->hasValidatedRoute()) {
        if (engine.routing().needsRevalidation(result->preferred()))
            throw std::runtime_error("Route changed during snapshot validation");
        drawRoute(engine, editor.points(), result.get(), {.preview = true});
    } else {
        auto reason = result->issues.empty() ? "Check route evidence" : result->issues.front().reason;
        drawRoute(engine, editor.points(), result.get(), {.preview = true, .message = "UNVERIFIED GPX    " + reason});
    }
}
namespace {
// Each piece belongs to a single geodesic, with turns already split at the sweep axis.
// Adjacent pieces meet on a shared cross-section. Only the actual ends have round caps.
OverlayPolygon corridorStrip(std::span<const GeoPoint> piece, double radius, bool start, bool end,
                             OverlayPaths &outline) {
    std::vector<GeoPoint> port, starboard;
    auto bearing = geodesicInverse(piece[0], piece[1]).initialBearingDegrees;
    if (start)
        for (int k = 0; k < 12; ++k)
            port.push_back(geodesicDirect(piece.front(), bearing + 90 + 15 * k, radius));
    for (size_t i = 0; i < piece.size(); ++i) {
        if (i)
            bearing = geodesicInverse(piece[i - 1], piece[i]).finalBearingDegrees;
        port.push_back(geodesicDirect(piece[i], bearing - 90, radius));
        starboard.push_back(geodesicDirect(piece[i], bearing + 90, radius));
    }
    if (end)
        for (int k = 1; k <= 12; ++k)
            port.push_back(geodesicDirect(piece.back(), bearing - 90 + 15 * k, radius));

    OverlayPolygon strip;
    auto &ring = strip.rings.emplace_back(port);
    ring.insert(ring.end(), starboard.rbegin() + int(end), starboard.rend());
    if (!start)
        ring.push_back(ring.front());
    // Stroke just the two sides so there is no crossbar at a world-copy boundary.
    if (!start || !end) {
        outline.paths.push_back(std::move(port));
        outline.paths.push_back(std::move(starboard));
    }
    return strip;
}
} // namespace

void RouteOverlay::drawRoute(api::Engine &engine, std::span<const Position> points, const api::RoutingResult *result,
                             Display options) {
    auto &[current, live, visible, proposal, repair, preview, message] = options;
    using namespace chart_api::chart;
    OverlayBatch batch;
    auto add = [&](OverlayGeometry geometry, OverlayStyle style) {
        batch.upsert.push_back(
            {base + batch.upsert.size(), std::move(geometry), style, {.pickable = false, .zOrder = 100}});
    };
    auto addLine = [&](std::span<const Position> points, OverlayStyle style) {
        auto line = geodesics.route(points);
        if (!line.paths.empty())
            add(std::move(line), style);
    };
    constexpr auto unchecked = 0xff006ae8U; // Orange
    const bool underway = live != nullptr;
    if (!preview && !visible) {
        // Remove the previous result geometry.
    } else if (result && result->hasValidatedRoute()) {
        const auto &routes = result->candidates;
        for (size_t j = routes.size(); j > 0; --j) {
            auto i = (current + j - 1) % routes.size();
            const auto &route = routes[i];
            const bool fillet = route.vessel.minimumTurningRadiusMeters > 0 && route.sweepAxis.size() > 2;
            if (i == current) {
                const auto &axis = route.sweepAxis.empty() ? route.waypoints : route.sweepAxis;
                for (size_t part = 1; part < axis.size(); ++part) {
                    double radius =
                        route.sweepAxis.empty() ? route.corridorRadiusMeters : route.sweepRadiiMeters.at(part - 1);
                    auto a = axis[part - 1], b = axis[part];
                    auto leg = geodesics.route(std::array{a, b});
                    // A stationary turn still has a swept area, even without a line.
                    if (a == b)
                        leg.paths.push_back({{a.longitude, a.latitude}, {b.longitude, b.latitude}});
                    constexpr auto edge = 0x7547239bU;
                    OverlayPaths outline;
                    for (size_t k = 0; k < leg.paths.size(); ++k) {
                        const auto &piece = leg.paths[k];
                        bool start = !k || leg.paths[k - 1].back() != piece.front();
                        bool end = k + 1 == leg.paths.size() || leg.paths[k + 1].front() != piece.back();
                        auto strip = corridorStrip(piece, radius, start, end, outline);
                        add(std::move(strip), {start && end ? edge : 0U, 0x337532c4U, 1, 10});
                    }
                    if (!outline.paths.empty())
                        add(std::move(outline), {edge, 0, 1});
                }
            }
            OverlayStyle style{i == current ? 0xffdf27cbU : 0xff967762U, 0, i == current ? 4. : 2.};
            if (fillet) {
                // Bow and stern extensions describe the sweep only.
                auto turns = route.sweepAxis;
                turns.front() = route.waypoints.front();
                turns.back() = route.waypoints.back();
                addLine(turns, style);
            } else
                addLine(route.waypoints, style);
            if (i == current) {
                if (underway && live->leg < route.legs.size()) {
                    const auto &leg = route.legs[live->leg];
                    addLine(std::array{leg.start, leg.end}, {0xff338020U, 0, 6.});
                }
                // Arc chords and hull extensions are not route points.
                if (!fillet)
                    for (auto p : route.waypoints)
                        add(OverlaySymbol{{p.longitude, p.latitude}, 0, OverlayGlyph::diamond},
                            {0xff441144U, 0xffffceffU, 1, 10});
                if (preview && message.empty())
                    message =
                        std::format("Plan {}/{}   {:.2f} NM   min depth {:.1f} m   UKC {:.1f} m", i + 1, routes.size(),
                                    routes[i].distanceNauticalMiles, *routes[i].minimumWaterDepthMeters,
                                    *routes[i].minimumUnderKeelClearanceMeters);
            }
        }
        // Keep the line that was drawn in sight, to compare it with the proposal.
        if (proposal && !underway)
            addLine(points, {unchecked, 0, 2.});
    } else {
        // Keep a failed search out of the editor, acceptance and guidance.
        // The warning stays on the map even if the issues page is closed.
        if (result && !result->unverifiedSketch.empty() && !repair) {
            addLine(points, {0xff2233ccU, 0, 4.});
            addLine(result->unverifiedSketch, {unchecked, 0, 2.});
            add(OverlayAnnotation{{20, 100}, tr("Unchecked sketch · Not for navigation"), true},
                {0xff1414ebU, 0xffffffffU, 1, 16});
        } else
            addLine(points, {result && !result->issues.empty() ? 0xff2233ccU : unchecked, 0, 4.});
        if (result && !result->issues.empty() && result->issues.front().position) {
            auto p = *result->issues.front().position;
            add(OverlaySymbol{{p.longitude, p.latitude}, 0, OverlayGlyph::cross}, {0xff1414ebU, 0, 4, 22});
        }
        if (result)
            for (auto p : result->gaps)
                add(OverlaySymbol{{p.longitude, p.latitude}, 0, OverlayGlyph::diamond},
                    {0xff111177U, 0xff0055ffU, 2, 14});
        for (auto p : points)
            add(OverlaySymbol{{p.longitude, p.latitude}, 0, OverlayGlyph::diamond}, {0xff441144U, 0xffffceffU, 1, 12});
    }
    if (preview && !message.empty())
        add(OverlayAnnotation{{20, 100}, message, true}, {0xff222222U, 0xffffddffU, 1, 16});
    for (size_t i = batch.upsert.size(); i < count; ++i)
        batch.remove.push_back(base + i);
    count = batch.upsert.size();
    auto applied = engine.overlays().apply(std::move(batch));
    if (!applied || !applied.value().rejected.empty()) {
        if (preview)
            throw std::runtime_error("Incomplete route preview overlay");
        std::cerr << "Cannot display route overlays\n";
    }
}

namespace {
constexpr double hitRadius = route::gripSize / 2;
Bounds square(Point p, double r) { return {p.x - r, p.y - r, p.x + r, p.y + r}; }
} // namespace
Point RouteOverlay::screen(Position p) const {
    return ChartCoordinates(frame.view, frame.size, frame.size).screenAtGeo({p.longitude, p.latitude});
}
RouteOverlay::Position RouteOverlay::position(Point p) const {
    auto geo = toGeographic(ChartCoordinates(frame.view, frame.size, frame.size).projectedAtScreen(p));
    return {geo.latitude, geo.longitude};
}
std::vector<OverlayScreenPath> RouteOverlay::screenLeg(Position from, Position to) const {
    const ChartCoordinates camera(frame.view, frame.size, frame.size);
    std::vector<OverlayScreenPath> lines;
    auto leg = geodesics.route(std::array{from, to});
    for (const auto &piece : leg.paths) {
        // Match the chart renderer: choose one world copy per piece, not per vertex.
        Bounds bounds;
        for (auto vertex : piece)
            bounds.include(toProjected(vertex));
        auto center = bounds.center();
        double shift = nearestWorldCopy(center, frame.view.center.x).x - center.x;
        for (size_t i = 0; i < piece.size(); ++i) {
            auto projected = toProjected(piece[i]);
            projected.x += shift;
            auto pixel = camera.screenAtProjected(projected);
            if (i == 0) {
                if (!lines.empty() && lines.back().points.back() == pixel)
                    continue;
                lines.emplace_back();
            }
            lines.back().points.push_back(pixel);
        }
    }
    return lines;
}
void RouteOverlay::waypoints(widgets::OverlayPainter &paint, Bounds panel, const api::RouteDraft &draft,
                             std::span<const api::RoutePoint> marks, std::uint32_t accent) const {
    auto [base, edge, key, ink] = widgets::panelColors(frame.palette);
    for (auto &mark : marks) {
        auto pos = screen(mark.position);
        if (pos.y < 12 || pos.y >= panel.south - 12 || pos.x < 12 || pos.x > frame.size.x - 12)
            continue;
        paint.add(OverlayAnnotation{pos, "pin-selected-google", false, 0, OverlayAnnotation::Style::openBridge},
                  {base, 0, 1, 24}, 100);
    }
    const auto &points = draft.points;
    for (size_t i = 0; i < points.size(); ++i) {
        auto pos = screen(points[i].position);
        if (pos.y < 12 || pos.y >= panel.south - 12 || pos.x < 12 || pos.x > frame.size.x - 12)
            continue;
        auto fill = points[i].generated ? key : accent;
        if (points[i].generated) {
            paint.add(
                OverlayScreenPath{{{pos.x, pos.y - 13}, {pos.x + 13, pos.y}, {pos.x, pos.y + 13}, {pos.x - 13, pos.y}},
                                  true},
                {base, fill, 2}, 101);
        } else
            paint.box(square(pos, 12), {base, fill, 2}, 101, 12);
        paint.text(pos, MeasureTool::pointName(i), 22, 12, points[i].generated ? ink : base, 102);
    }
}

Bounds RouteOverlay::handleGrip(widgets::OverlayPainter &paint, Bounds panel, std::span<const Position> points,
                                bool leg, std::size_t index, Point anchor, std::optional<Position> dragPoint,
                                std::uint32_t accent) const {
    auto [base, edge, key, ink] = widgets::panelColors(frame.palette);
    auto at = dragPoint ? screen(*dragPoint) : anchor;
    if (dragPoint) {
        auto line = [&](size_t i) {
            for (auto &path : screenLeg(points[i], *dragPoint))
                paint.add(std::move(path), {accent, 0, 4}, 100);
        };
        if (leg) {
            line(index);
            line(index + 1);
        } else {
            if (index)
                line(index - 1);
            if (index + 1 < points.size())
                line(index + 1);
        }
    }
    auto dir = route::direction(at, {}, [&](Point center, bool clear) {
        auto box = square(center, hitRadius);
        return box.west >= 0 && box.south >= 0 && box.east <= frame.size.x && box.north < panel.south &&
               (!clear || std::ranges::none_of(frame.obstacles, [&](Bounds b) { return b.intersects(box); }));
    });
    auto center = route::gripCenter(at, dir);
    auto grip = square(center, hitRadius);
    paint.add(OverlayScreenPath{{at, center}, false}, {base, 0, 3}, 101);
    paint.box(square(at, 7), {base, accent, 2}, 102, 7);
    paint.box(grip, {base, accent, 2}, 103, hitRadius);
    paint.text(center, leg ? "+" : MeasureTool::pointName(index), 40, 16, base, 104);
    return grip;
}
} // namespace chart::app
