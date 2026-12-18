#include "ui/language.hpp"
#include "ui/viewer_ui.hpp"
#include <format>
#include <limits>

namespace chart::app {

void ViewerUi::indicators(const UiFrame& frame, const ActivePlan& plan) {
    using namespace navigation;
    const auto size = frame.logical;
    const auto* key = piano_.centerChart(frame.view.center);
    const bool visible = !frame.batchMode && !frame.worldOverview && !frame.official &&
        !menuOpen() && !crosshair_.detailsOpen() && !statusBar_.expanded() &&
        layers_.display.showsNautical() && size.x >= 240 && size.y >= 160;
    Units units;
    std::string warning;
    if (visible && key) {
        if (reference_ != key->id) {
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
            if (!layers_.showZoom || chart.id() != key->id) continue;
            const auto native = page && page->panelScale ? page->panelScale :
                chart.compilationScale ? chart.compilationScale : key->scale;
            const auto ratio = magnification(native, displayedScale(frame.view), zoom_);
            zoom_ = ratio ? ratio->level : ZoomLevel::normal;
            if (zoom_ == ZoomLevel::normal) continue;
            const bool approximate = page || isCommunityChart(chart.id()) || !chart.compilationScale;
            warning = std::format("{} {}{:.1f}x", ui::tr(zoom_ == ZoomLevel::extreme ? "EXTREME OVERZOOM" :
                zoom_ == ZoomLevel::warning ? (ui::language() == "en" ? "OVERZOOM" : "Overzoom") :
                (ui::language() == "en" ? "SCALE" : "Scale")), approximate ? "~" : "", ratio->factor);
        }
    }
    auto layout = std::tuple{size, frame.palette, ui::tr(units.label()), warning};
    if (indicators_ == layout) return;
    constexpr auto id = std::numeric_limits<OverlayId>::max() - 5000;
    OverlayBatch batch;
    const auto ink = frame.palette == ChartPalette::night ? color(231, 130, 110) :
        frame.palette == ChartPalette::dusk ? color(229, 202, 159) : color(250, 251, 252);
    auto label = [&](OverlayId element, Point at, std::string value, double width, bool alert) {
        if (value.empty()) {
            batch.remove.push_back(element);
            batch.remove.push_back(element+2);
            return;
        }
        const auto left = at.x-5;
        const auto right = std::min(size.x-3,at.x+std::min(width,10.*value.size())+5);
        const auto y = at.y;
        batch.upsert.push_back({element+2,OverlayScreenPath{{{left,y-11},{right,y-11},{right,y+11},{left,y+11}},true},
            {0,color(13,30,48,211),0}, {.pickable=false,.zOrder=89}});
        batch.upsert.push_back({element, OverlayAnnotation{at, std::move(value), true, width},
            {alert ? color(255, 155, 77) : ink, color(14, 24, 33, 230), 1, 15},
            {.pickable = false, .zOrder = 90}});
    };
    label(id, {10, 21}, warning, size.x - 20, zoom_ >= ZoomLevel::warning);
    label(id + 1, {size.x - 145, 100}, ui::tr(units.label()), 137, false);
    if (renderer_.applyUiBatch(std::move(batch)).rejected.empty()) indicators_ = std::move(layout);
}
}
