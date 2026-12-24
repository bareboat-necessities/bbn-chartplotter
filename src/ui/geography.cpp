#include "ui/language.hpp"
#include "ui/viewer_ui.hpp"
#include "hydro/prediction.hpp"
#include "relief/vertical_datum.hpp"
#include <format>

namespace chart::app {
using namespace navigation;

namespace {
// The rest of the heading closes the panel.
constexpr double geoTab = 80;
}

bool ViewerUi::geoInput(const SDL_Event& e, Point size) {
    if (e.type == geoEvent) return layers_.geoPanel || layers_.landLine;
    if (e.type == SDL_MOUSEMOTION && !e.motion.state && contexts && !crosshair_.visible()) {
        if (layers_.geoPanel || layers_.landLine) return true;
    }
    if (e.type == SDL_WINDOWEVENT && e.window.event == SDL_WINDOWEVENT_LEAVE) return true;
    if (e.type == SDL_KEYDOWN) {
        const auto k = e.key.keysym;
        if (!(k.mod & KMOD_CTRL) || k.mod & (KMOD_SHIFT | KMOD_GUI | KMOD_ALT)) return false;
        auto* flag = k.sym == SDLK_g ? &layers_.geoPanel : k.sym == SDLK_l ? &layers_.landLine :
            k.sym == SDLK_d ? &layers_.depths : nullptr;
        if (!flag) return false;
        if (!e.key.repeat) *flag = !*flag;
        if (layers_.depths && k.sym == SDLK_d) layers_.geoPanel = true;
        layerMenu_.setEntries(layers_.entries(options_));
        return true;
    }
    const auto panel = geographyPanel(size);
    if (!panel.valid()) return false;
    Point p;
    if (e.type == SDL_FINGERDOWN) p = {e.tfinger.x * size.x, e.tfinger.y * size.y};
    else if (e.type == SDL_MOUSEBUTTONDOWN && e.button.which != SDL_TOUCH_MOUSEID)
        p = {double(e.button.x), double(e.button.y)};
    else return false;
    if (p.x < panel.west || p.x >= panel.east || p.y < panel.south || p.y >= panel.south + 44) return false;
    if (const int column = int((p.x - panel.west) / geoTab); column < 3) tab = Context(column);
    else {
        layers_.geoPanel = false;
        layerMenu_.setEntries(layers_.entries(options_));
    }
    consumedTap_ = true;
    return true;
}

Bounds ViewerUi::geographyPanel(Point size) const {
    if (!layers_.geoPanel || size.x < 300 || size.y < 240) return {};
    return {8, 40, 290, std::min(500., chartBottom(size) - (underTouchButtons(size, 290) ? touchRowHeight : 8))};
}

void ViewerUi::drawGeography(const UiFrame& f) {
    if (!contexts || f.batchMode) return;
    const auto size = f.logical;
    const ChartCoordinates camera(f.view, size, size);
    const auto center = toGeographic(f.view.center);
    if (water && !water->evaluationOnly()) contexts->stations(water->read());
    contexts->submit(Context::center, center);
    const auto [x, y] = mousePosition();
    std::optional<GeoPoint> cursor;
    if (crosshair_.visible()) cursor = center;
    else if (SDL_GetMouseFocus() && x >= 0 && y >= 0 && x < size.x && y < size.y) {
        auto world = camera.projectedAtScreen({x, y});
        if (std::abs(world.y) <= worldWidth / 2) cursor = toGeographic(world);
    }
    contexts->submit(Context::cursor, cursor);
    contexts->boat(vessel);
    if (!geoPainted && !layers_.geoPanel && !layers_.landLine) return;
    geoPainted = layers_.geoPanel || layers_.landLine;
    const auto result = contexts->read(tab);
    const auto& shore = result.shore;
    const bool allow = !menuOpen() && !crosshair_.detailsOpen() && !statusBar_.expanded();
    constexpr auto first = std::numeric_limits<OverlayId>::max() - 7000;
    OverlayBatch batch;
    const auto unit = layers_.display.soundingUnit;
    const auto ink = f.palette == ChartPalette::night ? color(238, 146, 121) : color(248, 251, 255);
    const auto dark = color(13, 31, 45, 232);
    auto add = [&](OverlayGeometry shape, OverlayStyle style) {
        batch.upsert.push_back({first + batch.upsert.size(), std::move(shape), style,
                                {.pickable = false, .zOrder = 94}});
    };
    if (allow && layers_.landLine && shore && shore->land && result.position == shore->origin &&
        shore->land->metres > 0.01)
        add(OverlayScreenPath{{camera.screenAtGeo(shore->origin), camera.screenAtGeo(shore->land->point)}, false},
            {color(238, 130, 43), 0, 2});
    if (const auto panel = geographyPanel(size); allow && panel.valid()) {
        const double bottom = panel.north;
        add(OverlayScreenPath{{{8,40}, {290,40}, {290,bottom}, {8,bottom}}, true}, {ink,dark,1});
        add(OverlayScreenPath{{{264,54}, {276,66}}, false}, {ink,0,2});
        add(OverlayScreenPath{{{264,66}, {276,54}}, false}, {ink,0,2});
        constexpr const char* names[]{"CENTER", "CURSOR", "BOAT"};
        for (int i = 0; i < 3; ++i)
            add(OverlayAnnotation{{17 + i * geoTab, 60}, ui::language() == "en" ? names[i] : ui::tr(i == 0 ? "Center" : i == 1 ? "Cursor" : "Boat"), true, geoTab - 10},
                {i == int(tab) ? color(250, 186, 80) : ink, 0, 1, 14});
        double row = 88;
        auto line = [&](std::string value) {
            if (row + 10 < bottom) add(OverlayAnnotation{{16,row}, std::move(value), true, 266}, {ink,0,1,14});
            row += 20;
        };
        if (!result.position && result.lastKnown) {
            line(result.fix==Fix::lost ? "Fix lost - last known" : "Stale - last known");
            line(std::format("{:.5f}, {:.5f}",result.lastKnown->latitude,result.lastKnown->longitude));
        } else if (!result.position) line(ui::tr("Position unavailable"));
        else {
            auto p = *result.position;
            line(std::format("{:.5f}, {:.5f}", p.latitude, p.longitude));
            if (result.fromBoat) {
                auto bearing = *result.fromBoat;
                if (bearing.distanceMetres >= 1) line(std::format("From boat {:.2f} NM {:.0f} T", bearing.distanceMetres/1852, bearing.initialBearingDegrees));
            }
            if (const auto& w = result.water) {
                if (w->prediction && w->applicable) {
                    const auto& ref = *w->applicable;
                    line(std::format("{} {:.2f} NM",ref.series->station.name,ref.fromQuery.distanceMetres/1852));
                    const auto& t = *w->prediction;
                    line(std::format("Station {:.2f} {} {}{}",displaySoundingDepth(t.now.value,unit),
                        depthUnitSuffix(unit),t.rising ? "rising" : "falling",
                        ref.connection==Connection::unknown ? " (?)" : ""));
                    if (t.nextHigh && t.nextLow)
                        line(std::format("H {:%H:%M}   L {:%H:%M} UTC",t.nextHigh->utc,t.nextLow->utc));
                }
                const auto& v = w->current;
                if (v.speed) {
                    const auto label = v.quality==hydro::Quality::direct ? "Station" :
                        v.quality==hydro::Quality::reference ? "Nearby" : "Estimate";
                    line(std::format("{} {:.2f} kn {}",label,*v.speed*3600/1852,
                        v.towardsTrue ? std::format("{:.0f} T",*v.towardsTrue) : "slack"));
                } else if (v.quality==hydro::Quality::conflicting) line("Currents disagree");
            }
            if (!result.details) line(result.unavailable ? "No chart index" : "Chart lookup pending");
            else if (result.details->incomplete) line("Partial or uncertain coverage");
            if (shore) {
                line(std::format("Land checked {:%T} UTC", std::chrono::floor<std::chrono::seconds>(shore->updated)));
                if (shore->origin != p) line("Previous location");
                else if (const auto& l = shore->land) {
                    line(l->inside ? "Inside land" : std::format("Land {:.3f} NM", l->nauticalMiles()));
                    if (l->bearingTrue) line(std::format("Bearing {:.0f} T", *l->bearingTrue));
                    line(std::format("{:.5f}, {:.5f}", l->point.latitude, l->point.longitude));
                    line(l->source.metadata.cell + (shore->incomplete ? " (partial)" : ""));
                } else line("Land unavailable");
            }
            if (result.details) for (const auto& d : result.details->charts) {
                line(d.chart.metadata.cell);
                if (d.nearbyMinimum) {
                    const auto& sample = d.soundings.front();
                    const auto least = displayDepth(*d.nearbyMinimum, sample.units, unit);
                    line(std::format("Nearby {:.2f} {} {} ({} pt)", least.value, least.units,
                        chartDatumName(sample.datum), d.soundings.size()));
                }
                if (!layers_.depths) break;
                for (const auto& s : d.soundings) {
                    const auto depth = displayDepth(s.depth, s.units, unit);
                    line(std::format("{:.2f} {} at {:.0f} m", depth.value, depth.units, s.metresAway));
                }
                for (const auto& a : d.areas) if (a.value && a.upperValue) {
                    const auto upper = displayDepth(*a.upperValue, a.units, unit);
                    line(std::format("Area {} to {} {}", displayDepth(*a.value, a.units, unit).value,
                        upper.value, upper.units));
                }
                for (const auto& h : d.hazards) if (h.value) {
                    const auto depth = displayDepth(*h.value, h.units, unit);
                    line(std::format("Hazard {} {}", depth.value, depth.units));
                }
            }
        }
    }
    for (auto i = batch.upsert.size(); i < 24; ++i) batch.remove.push_back(first + i);
    renderer_.applyUiBatch(std::move(batch));
}
}
