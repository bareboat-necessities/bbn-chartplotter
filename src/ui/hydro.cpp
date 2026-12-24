#include "ui/language.hpp"
#include "ui/navigation_layout.hpp"
#include "ui/viewer_ui.hpp"
#include "hydro/prediction.hpp"
#include "hydro/civil_time.hpp"
#include <format>

namespace chart::app {
using namespace std::chrono;

namespace {
std::string_view eventName(hydro::EventType type) {
    using enum hydro::EventType;
    switch (type) {
    case high: return "High";
    case low: return "Low";
    case slack: return "Slack";
    case flood: return "Max flood";
    case ebb: return "Max ebb";
    }
    return {};
}
}

bool ViewerUi::hydroInput(const SDL_Event& e, Point size) {
    if (e.type == waterEvent) return true;
    if (e.type == SDL_KEYDOWN) {
        const auto k = e.key.keysym;
        if (selectedStation && k.sym == SDLK_ESCAPE) { selectedStation.reset(); timeMinutes = 0; return true; }
        if (!(k.mod & KMOD_CTRL) || k.mod & (KMOD_SHIFT | KMOD_GUI | KMOD_ALT)) return false;
        if (k.sym != SDLK_t && k.sym != SDLK_c) return false;
        auto& flag = k.sym == SDLK_t ? layers_.tides : layers_.currents;
        if (!e.key.repeat) flag = !flag;
        layerMenu_.setEntries(layers_.entries(options_));
        return true;
    }
    Point p;
    if (e.type == SDL_FINGERDOWN) p = {e.tfinger.x * size.x, e.tfinger.y * size.y};
    else if (e.type == SDL_MOUSEBUTTONDOWN && e.button.which != SDL_TOUCH_MOUSEID && e.button.button == SDL_BUTTON_LEFT)
        p = {double(e.button.x), double(e.button.y)};
    else return false;
    const auto panel = stationPanel(size);
    const auto width = panel.east-panel.west, top = panel.south;
    if (panel.valid() && p.x >= panel.west && p.x < panel.east && p.y >= top && p.y < panel.north) {
        if (p.y < top+42 && p.x > width-36) { selectedStation.reset(); timeMinutes = 0; }
        else if (p.y < top+53) stationLocal = !stationLocal;
        else if (p.y > top+163) { hoursShown = 72-hoursShown; timeMinutes = 0; }
        else if (!selectedStation->eventsOnly) timeMinutes = int(std::clamp((p.x-24)/(width-24),0.,1.) * hoursShown * 60);
    } else {
        auto hit = std::ranges::find_if(markers, [&](const auto& m) {
            return std::hypot(p.x-m.point.x,p.y-m.point.y) < 23;
        });
        if (hit == markers.end()) return false;
        selectedStation = *hit;
        if (hit->eventsOnly) timeMinutes = 0;
        layers_.geoPanel = false;
        layerMenu_.setEntries(layers_.entries(options_));
    }
    consumedTap_ = true;
    return true;
}

Bounds ViewerUi::stationPanel(Point size) const {
    if (!selectedStation || layers_.geoPanel) return {};
    // Room for the graph and its texts. The last two lines need the full height.
    constexpr double full = 258, least = 205;
    const NavigationLayout box(size.x, layers_.gps, layers_.compass);
    const bool indicators = box.left < box.right;
    auto width = std::min(460., size.x - 24);
    const auto limit = chartBottom(size) - (underTouchButtons(size, 12 + width) ? touchRowHeight : 4);
    auto below = 112.;
    if (layers_.showUnits && 12 + width > box.right - 190) below = box.unitsTop() + 40;
    else if (indicators && 12 + width > box.left) below = std::max(below, box.top + 78);
    const auto top = limit - below >= least ? below : std::max(4., limit - full);
    // In a short window the panel moves up beside the GPS and compass.
    if (indicators && top < below) width = std::min(width, box.left - 44);
    if (limit - top < least || width < 200) return {};
    return {12, top, 12 + width, std::min(top + full, limit)};
}

void ViewerUi::drawHydro(const UiFrame& f) {
    if (!hydroPainted && !layers_.tides && !layers_.currents) return;
    const auto size = f.logical;
    const auto scene = water ? water->read() : nullptr;
    const bool allowed = !menuOpen() && !statusBar_.expanded() && !crosshair_.detailsOpen() &&
        !f.batchMode && size.x >= 280 && size.y >= 180;
    hydroPainted = layers_.tides || layers_.currents;
    markers.clear();
    constexpr auto first = std::numeric_limits<OverlayId>::max()-8000;
    OverlayBatch batch;
    const auto ink = f.palette == ChartPalette::night ? color(248,150,122) : color(248,251,255);
    const auto dark = color(12,30,44,235);
    const auto sea = f.palette == ChartPalette::night ? color(210,112,82) : color(37,198,220);
    auto add = [&](OverlayGeometry shape, OverlayStyle style, int z=85) {
        batch.upsert.push_back({first+batch.upsert.size(),std::move(shape),style,{.pickable=false,.zOrder=z}});
    };
    auto label = [&](Point p,std::string value,double width,int z=86) {
        if (z == 86) {
            width = std::min(width, 8.5*value.size());
            p.x = std::clamp(p.x,5.,size.x-width-6);
            const auto left = p.x-3, right = p.x+width+3;
            add(OverlayScreenPath{{{left,p.y-9},{right,p.y-9},{right,p.y+9},{left,p.y+9}},true},
                {0,color(13,30,48,205),0},z-1);
        }
        add(OverlayAnnotation{p,std::move(value),true,width},{ink,dark,1,13},z);
    };
    if (allowed && layers_.tides && water && water->evaluationOnly())
        label({10,76},"CHS IWLS · NOT FOR NAVIGATION",std::min(264.,size.x-12));
    const auto now = floor<seconds>(system_clock::now());
    const auto when = now + minutes(timeMinutes);
    // Stored heights stay metres. Show them in the selected sounding unit.
    const auto unit = layers_.display.soundingUnit;
    const auto suffix = depthUnitSuffix(unit);
    const auto height = [unit](double metres) { return displaySoundingDepth(metres, unit); };
    const hydro::Series* selected{};
    const ChartCoordinates camera(f.view,size,size);
    auto draw = [&](const hydro::Series& s) {
        const auto& station = s.station;
        const auto p = camera.screenAtGeo(station.position);
        if (selectedStation && selectedStation->id == station.id && selectedStation->bin == station.bin &&
            selectedStation->product == station.product) selected = &s;
        if (p.x < 20 || p.x > size.x-20 || p.y < 45 || p.y > size.y-statusHeight()-piano_.height()-30 ||
            (p.y < (size.x < 490 ? 184 : 134) && p.x > size.x-213) || markers.size()>=10 ||
            touch_.buttons().intersects({p.x-20,p.y-20,p.x+20,p.y+20})) return;
        for (const auto& marker : markers)
            if (std::abs(marker.point.x-p.x)<125 && std::abs(marker.point.y-p.y)<54) return;
        markers.push_back({p,station.id,station.bin,station.product,s.kind==hydro::Kind::events});
        if (s.kind==hydro::Kind::events) {
            const auto* next=s.nextEvent(when);
            const auto type=station.product==hydro::Product::tide ? "T" : "C";
            label(p,next ? std::format("{} {} {:%H:%M}Z",type,eventName(next->type),next->utc) :
                           std::format("{} expired",type),158);
            return;
        }
        auto v = s.at(when);
        if (!v) { label(p,"N/A",48); return; }
        const bool detail = groundMetresPerPixel(f.view)<80;
        if (station.product == hydro::Product::tide) {
            const auto next = s.at(when+minutes(10));
            const double level = std::clamp(double(v->value),-2.,2.)*5.;
            add(OverlayScreenPath{{{p.x-6,p.y-14},{p.x+6,p.y-14},{p.x+6,p.y+14},{p.x-6,p.y+14}},true},
                {ink,dark,1});
            add(OverlayScreenPath{{{p.x,p.y+12},{p.x,p.y-level}},false},{sea,0,8});
            if (detail) label({p.x+10,p.y},std::format("{:.2f} {} {}",height(v->value),suffix,
                !next ? "" : next->value>v->value ? "UP" : "DN"),100);
        } else {
            const double speed = std::hypot(v->value,v->north);
            if (speed<.025) label(p,"Slack",60);
            else {
                const double bearing = std::atan2(v->value,v->north)*180/std::numbers::pi;
                auto target = camera.screenAtGeo(geodesicDirect(station.position,bearing,100));
                const double a = std::atan2(target.y-p.y,target.x-p.x);
                auto at = [&](double x,double y) {
                    return Point{p.x+x*std::cos(a)-y*std::sin(a),p.y+x*std::sin(a)+y*std::cos(a)};
                };
                double length = std::clamp(9.+speed*8,10.,26.);
                add(OverlayScreenPath{{at(length,0),at(length-9,7),at(length-9,3),at(-length,3),
                    at(-length,-3),at(length-9,-3),at(length-9,-7)},true},{dark,sea,1.5});
                if (detail) label({p.x+12,p.y+15},std::format("{:.1f} kn",speed*3600/1852),80);
            }
        }
        if (groundMetresPerPixel(f.view)<12) label({p.x-8,p.y-25},station.name,160);
    };
    if (allowed && scene) {
        if (layers_.currents) for (const auto& s : scene->currents.stations) draw(s);
        if (layers_.tides) for (const auto& s : scene->tides.stations) draw(s);
    }
    if (allowed && hydroPainted && markers.empty() && !layers_.geoPanel)
        label({10,52},water && (!scene || water->pending()) ?
            ui::tr("Stations pending") : ui::tr("No prepared stations in view"),240);
    if (allowed && !selected) { selectedStation.reset(); timeMinutes = 0; }
    if (const auto panel = stationPanel(size); selected && panel.valid()) {
        const double width = panel.east-panel.west, top = panel.south, bottom = panel.north;
        const auto& s = *selected;
        const bool tide = s.station.product == hydro::Product::tide;
        const auto clock = [&](hydro::Time t) { return hydro::stationClock(s,t,stationLocal); };
        add(OverlayScreenPath{{{panel.west,top},{panel.east,top},{panel.east,bottom},{panel.west,bottom}},true},{ink,dark,1},95);
        const bool canada = s.station.provider == hydro::Provider::canada;
        const bool norway = s.station.provider == hydro::Provider::norway;
        label({23,top+19},(canada ? "CHS IWLS  " : norway ? "Kartverket  " : s.station.provider == hydro::Provider::xtide ? "TCD  " : "NOAA  ") + s.station.name,width-60,96);
        for (const double y : {-6.,6.})
            add(OverlayScreenPath{{{panel.east-26,top+21-y},{panel.east-14,top+21+y}},false},{ink,0,2},96);
        auto value = [&](hydro::Sample v) { return tide ? height(v.value) : std::hypot(double(v.value),double(v.north))*3600/1852; };
        auto v = s.at(when);
        auto units = tide ? std::format("{} {}",suffix,canada ? "station datum" : norway ? "CD" : "MLLW") : std::format("kn bin {}",s.station.bin);
        if (s.kind==hydro::Kind::events) {
            label({23,top+43},std::format("Events only   {}   {}",clock(when),units),width-20,96);
            double y=top+72;
            for (const auto& e : s.events) {
                if (e.utc<=when || e.utc>now+hours(hoursShown)) continue;
                auto amount=e.type==hydro::EventType::slack ? std::string{} :
                    std::format("{:.2f}",tide ? height(e.value) : std::abs(double(e.value))*3600/1852);
                label({23,y},std::format("{}   {}   {}",clock(e.utc),eventName(e.type),amount),width-20,96);
                if ((y+=20)>top+153) break;
            }
            if (y==top+72) label({23,y},"No more events in window",width-20,96);
            label({23,top+174},std::format("Now to +{} h    Tap for {} h",hoursShown,72-hoursShown),width-20,96);
            label({23,top+194},"NOAA subordinate station",width-20,96);
        } else {
            label({23,top+43},std::format("{} {}  {}",ui::tr("Prediction"),clock(when),
                v ? std::format("{:.2f} {}",value(*v),units) : (ui::language() == "en" ? "unavailable" : ui::tr("Unavailable"))),width-20,96);
            std::vector<Point> curve;
            double low = 0, high = .01;
            for (int m=0;m<=60*hoursShown;m+=10) {
                auto point = s.at(now+minutes(m));
                if (!point) break;
                const auto y = value(*point);
                low = std::min(low,y); high = std::max(high,y);
                curve.push_back({24+(width-24)*m/(60*hoursShown),y});
            }
            for (auto& p : curve) p.y = top+150-(p.y-low)*85/(high-low);
            if (curve.size()>1) add(OverlayScreenPath{std::move(curve),false},{sea,0,2},96);
            const double x = 24+(width-24)*timeMinutes/(60*hoursShown);
            add(OverlayScreenPath{{{x,top+60},{x,top+156}},false},{ink,0,1},97);
            label({23,top+174},std::format("Now to +{} h    Tap for {} h",hoursShown,72-hoursShown),width-20,96);
            if (auto t = hydro::tide(s,when); t && t->nextHigh && t->nextLow)
                label({23,top+193},std::format("{} {}   {} {}",ui::tr("High"),clock(t->nextHigh->utc),ui::tr("Low"),clock(t->nextLow->utc)),width-20,96);
            else if (!tide) {
                auto next = [&](hydro::EventType type) {
                    for (const auto& e : s.events) if (e.type == type && e.utc>when) return clock(e.utc);
                    return std::string("--");
                };
                label({23,top+193},std::format("Slack {}   Flood {}   Ebb {}",next(hydro::EventType::slack),
                    next(hydro::EventType::flood),next(hydro::EventType::ebb)),width-20,96);
            }
            if (bottom>=top+228) {
                if (canada) label({23,top+214},"Bareboat Necessities · Non-commercial only",width-20,96);
                else if (norway) label({23,top+214},"Kartverket, Hydrographic Service · CC BY 4.0",width-20,96);
                else if (tide && s.observed && s.observed->recent(now)) {
                    const auto& o = *s.observed;
                    label({23,top+214},std::format("Observed {:.2f} {} {} {} [{}]",height(o.metres),suffix,clock(o.utc),
                        o.quality=="v" ? "verified" : "preliminary",o.flags),width-20,96);
                } else if (!tide && v) {
                    const auto speed = std::hypot(v->value,v->north);
                    const auto bearing = std::fmod(std::atan2(v->value,v->north)*180/std::numbers::pi+360.,360.);
                    label({23,top+214},std::format("{}   {}",speed<.025 ? std::string("Slack") : std::format("Flow {:.0f} T",bearing),
                        s.station.depthMetres ? std::format("Depth {:.1f} {}",height(*s.station.depthMetres),suffix) : "Depth unknown"),width-20,96);
                }
            }
        }
        if (bottom>=top+248) {
            const auto end=s.samples.empty() ? s.events.back().utc : s.samples.back().utc;
            const auto distance=geodesicInverse(toGeographic(f.view.center),s.station.position).distanceMetres;
            label({23,top+236},std::format("{:.4f}, {:.4f}  {:.2f} NM  End {:%m-%d %R}Z",
                s.station.position.latitude,s.station.position.longitude,distance/1852,end),width-20,96);
        }
    }
    for (auto i=batch.upsert.size(); i<80; ++i) batch.remove.push_back(first+i);
    renderer_.applyUiBatch(std::move(batch));
}
}
