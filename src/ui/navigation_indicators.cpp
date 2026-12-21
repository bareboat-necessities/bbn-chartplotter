#include "ui/navigation_layout.hpp"
#include <numbers>
#include "ui/language.hpp"
#include "ui/viewer_ui.hpp"
#include <format>
#include <limits>

namespace chart::app {

void ViewerUi::indicators(const UiFrame& frame, const ActivePlan& plan) {
    using namespace navigation;
    const auto size = frame.logical;
    const auto* key = piano_.centerChart(frame.view.center);
    const bool controls = !frame.batchMode && !(layers_.geoPanel && size.x < 510) &&
        !menuOpen() && !crosshair_.detailsOpen() && !statusBar_.expanded() &&
        size.x >= 240 && size.y >= 160;
    const bool visible = controls && !frame.worldOverview && !frame.official && layers_.display.showsNautical();
    Units units;
    std::string warning;
    // The center chart lookup lags the camera while it pans or zooms. Only
    // magnification needs it: the units follow the drawn charts, so the
    // label must not disappear on every frame of a camera move.
    if (visible) {
        if (key && reference_ != key->id) {
            zoom_ = ZoomLevel::normal;
            reference_ = key->id;
        }
        for (const auto& active : plan.charts) {
            const auto& chart = *active.chart;
            const auto& page = chart.rasterPage;
            if (layers_.showUnits) {
                if (page) units.add(printedUnit(page->depthUnits));
                else if (layers_.display.shows(ChartLayer::soundings) &&
                         std::ranges::any_of(chart.tiles, [](const Tile& t) { return t.layer == ChartLayer::soundings; }))
                    units.add(layers_.display.soundingUnit);
            }
            if (!key || !layers_.showZoom || chart.id() != key->id) continue;
            const auto native = page && page->panelScale ? page->panelScale :
                chart.compilationScale ? chart.compilationScale : key->scale;
            const auto ratio = magnification(native, displayedScale(frame.view), zoom_);
            zoom_ = ratio ? ratio->level : ZoomLevel::normal;
            if (zoom_ == ZoomLevel::normal) continue;
            const bool approximate = page || isCommunityChart(chart.id()) || !chart.compilationScale;
            warning = std::format("{}{:.1f}x", approximate ? "~" : "", ratio->factor);
        }
    }
    const bool compass = controls && layers_.compass;
    const bool gps = controls && layers_.gps;
    const unsigned flags = unsigned(fix) | unsigned(orientation.mode) << 3 | orientation.unavailable << 5 |
        gps << 6 | compass << 7 | following() << 8 | unsigned(zoom_) << 9;
    const NavigationLayout box(size.x, gps, compass);
    auto layout = std::tuple{size, frame.palette,
                             box.unitsTop()+32 <= size.y-statusHeight()-piano_.height() ?
                                 ui::tr(units.label()) : std::string{}, warning, flags,
                             compass ? frame.view.rotation : 0.};
    if (indicators_ == layout) return;
    constexpr auto first = std::numeric_limits<OverlayId>::max() - 5000;
    OverlayBatch batch;
    const bool night = frame.palette == ChartPalette::night;
    const bool dusk = frame.palette == ChartPalette::dusk;
    const auto ink = night ? color(246,148,123) : dusk ? color(246,219,183) : color(244,251,255);
    const auto base = night ? color(35,16,22,246) : color(10,30,48,243);
    const auto rim = night ? color(144,75,71) : color(119,154,171);
    const auto cool = night ? color(229,137,107) : dusk ? color(132,203,204) : color(104,227,244);
    const auto amber = night ? color(236,141,64) : color(255,195,72);
    const auto red = night ? color(236,72,62) : color(255,100,92);
    auto path = [&](std::vector<Point> pts, unsigned stroke, unsigned fill = 0, double width = 2, int z = 94) {
        batch.upsert.push_back({first + batch.upsert.size(), OverlayScreenPath{std::move(pts),fill != 0},
            {stroke,fill,width}, {.pickable=false,.zOrder=z}});
    };
    auto label = [&](Point p, std::string value, double width, double height, unsigned tint) {
        batch.upsert.push_back({first + batch.upsert.size(), OverlayAnnotation{p,std::move(value),false,width},
            {tint,0,1,height}, {.pickable=false,.zOrder=96}});
    };
    auto icon = [&](Point p, const char* name, double side, unsigned tint) {
        batch.upsert.push_back({first + batch.upsert.size(),
            OverlayAnnotation{p,name,false,0,OverlayAnnotation::Style::openBridge},
            {tint,0,1,side}, {.pickable=false,.zOrder=95}});
    };
    auto polar = [](Point c, double degrees, double radius) {
        const auto a = degrees * std::numbers::pi / 180.;
        return Point{c.x + radius * std::sin(a), c.y - radius * std::cos(a)};
    };
    auto panel = [&](double x, double y, double w, double h, unsigned border) {
        std::vector<Point> pts;
        for (int i=0; i<4; ++i) {
            Point c{x+(i<2 ? w-9 : 9), y+(i==1 || i==2 ? h-9 : 9)};
            for (int j=0; j<=4; ++j) pts.push_back(polar(c,90*i+22.5*j,9));
        }
        path(std::move(pts),border,base,1.3,92);
    };
    auto disc = [&](Point c, double r, unsigned border, unsigned fill, int z) {
        std::vector<Point> pts;
        for (int i=0; i<32; ++i) pts.push_back(polar(c,i*11.25,r));
        path(std::move(pts),border,fill,1.4,z);
    };
    if (gps || compass) panel(box.left,box.top,box.right-box.left,70,rim);
    if (gps && compass) path({{box.divider,box.top+10},{box.divider,box.top+60}},rim,0,1);
    if (gps) {
        const double x = box.left+43, y = box.top+24;
        const auto tint = fix == Fix::absent ? color(154,169,180) : fix == Fix::lost ? red :
            fix == Fix::recent ? color(69,211,147) : fix == Fix::enhanced ? color(82,174,255) : amber;
        disc({x,y},17,tint,base,93);
        disc({x,y},14,tint,tint,94);
        constexpr const char* symbols[]{"satellite-off","sensor-gps-bad","time",
                                        "sensor-gps-low","sensor-gps-medium","sensor-gps-full"};
        icon({x,y},symbols[int(fix)],22,color(9,24,37));
        constexpr const char* names[]{"NO GPS","FIX LOST","STALE","WEAK FIX","GPS FIX","GPS+"};
        label({x,box.top+55},ui::tr(names[int(fix)]),78,14,ink);
    }
    if (compass) {
        const Point c{box.right-52,box.top+24};
        disc(c,18,rim,base,93);
        for (int i=0; i<360; i+=90) path({polar(c,i,15),polar(c,i,18)},ink,0,1.5);
        const auto a = frame.view.rotation;
        const auto l = polar(c,a-90,5), r = polar(c,a+90,5);
        path({polar(c,a,15),l,r},red,red,1);
        path({polar(c,a+180,15),l,r},ink,ink,1);
        disc(c,2.5,base,base,95);
        constexpr const char* symbols[]{"heading-n-up-proposal","heading-c-up-proposal",
                                        "heading-h-up-proposal","rotate"};
        icon({c.x-33,c.y},symbols[int(orientation.mode)],22,orientation.unavailable ? amber : ink);
        if (following()) icon({c.x+33,c.y},"location-generic",20,cool);
        constexpr const char* modes[]{"NORTH UP","COURSE UP","HEADING UP","MANUAL"};
        const auto mode = orientation.unavailable ?
            (orientation.mode == Mode::course ? "NO COURSE" : "NO HEADING") : modes[int(orientation.mode)];
        label({c.x,box.top+55},ui::tr(mode),98,14,orientation.unavailable ? amber : ink);
    }
    if (!std::get<2>(layout).empty()) {
        const auto& text = std::get<2>(layout);
        const double y = box.unitsTop()+16;
        if (units.mixed || units.first == SoundingUnit::any) {
            const double w = std::clamp(24.+11*text.size(),104.,190.);
            panel(box.right-w,y-16,w,32,amber);
            label({box.right-w/2,y},text,w-16,16,amber);
        } else {
            const auto light = night ? color(237,137,108) : dusk ? color(250,225,194) : color(255,255,255);
            const double height = size.x < 490 ? 29. : 36.;
            batch.upsert.push_back({first + batch.upsert.size(),
                OverlayAnnotation{{box.right-95,y},text,false,186,OverlayAnnotation::Style::embossed},
                {light,0,1,height}, {.pickable=false,.zOrder=96}});
        }
    }
    if (!warning.empty()) {
        const bool extreme = zoom_ == ZoomLevel::extreme;
        const bool alert = zoom_ >= ZoomLevel::warning;
        const auto tint = extreme ? red : alert ? amber : cool;
        const auto title = ui::tr(extreme ? "EXTREME OVERZOOM" : alert ?
            (ui::language()=="en" ? "OVERZOOM" : "Overzoom") : (ui::language()=="en" ? "SCALE" : "Scale"));
        const double w = std::min({size.x-20,270.,116.+9*title.size()});
        // The geographic tabs start at y=40, even when both overlays are open.
        panel(10,6,w,30,tint);
        icon({31,21},alert ? "warning-google" : "search",26,tint);
        label({46+(w-112)/2,21},title,w-112,14,ink);
        path({{w-62,11},{w-62,31}},rim,0,1);
        label({w-26,21},warning,64,17,tint);
    }
    for (auto i=batch.upsert.size(); i<40; ++i) batch.remove.push_back(first+i);
    if (renderer_.applyUiBatch(std::move(batch)).rejected.empty()) indicators_ = std::move(layout);
}
}
