/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "ui/language.hpp"
#include "ui/viewer_ui.hpp"

#include <algorithm>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <syncstream>
#include <utility>

namespace chart::app {

ViewerUi::ViewerUi(Renderer& renderer, SelectionInspector& inspector, bool touchCrosshair,
                   ViewerLayers& layers, LayerMenuOptions options)
    : renderer_(renderer), inspector_(inspector), layers_(layers), options_(options), crosshair_(touchCrosshair),
      packs_(options.offline) {
    traceStatus_ = std::getenv("BBN_STATUS_TRACE") != nullptr;
    layerMenu_.setEntries(layers_.entries(options_));
}

ViewerUi::Action ViewerUi::applyLayers(Interaction& interaction) {
    const auto changes = layerMenu_.takeChanges();
    if (changes.empty()) return Action::redraw;
    const auto previous = layers_;
    layers_.apply(changes, interaction.view());
    if (layers_ == previous) return Action::redraw;

    layerMenu_.setEntries(layers_.entries(options_));
    if (layers_.providers == previous.providers && layers_.display == previous.display &&
        layers_.reliefStyle == previous.reliefStyle) return Action::redraw;
    renderer_.setChartDisplay(layers_.display);
    if (layers_.reliefStyle != previous.reliefStyle) interaction.setReliefStyle(layers_.reliefStyle);
    const bool providersChanged = layers_.providers.charts != previous.providers.charts;
    if (providersChanged && !piano_.quilt()->reference.empty() &&
        !layers_.providers.charts.includesCell(piano_.quilt()->reference)) {
        piano_.releaseReference();
    }
    resetInspection();
    return providersChanged ? Action::providersChanged : Action::redraw;
}

ViewerUi::Action ViewerUi::handle(const SDL_Event& event, Point size, Interaction& interaction) {
    if (packs_.handle(event, size)) {
        if (event.type < SDL_USEREVENT) {
            interaction.cancelGesture();
            piano_.cancel();
            crosshair_.cancelGesture();
        }
        return Action::redraw;
    }
    const bool joinMap = interaction.navigating() &&
        (event.type == SDL_FINGERDOWN || event.type == SDL_MOUSEBUTTONDOWN);
    if (!joinMap && statusBar_.handle(event)) {
        if (statusBar_.takePackRequest()) packs_.show();
        piano_.cancel();
        crosshair_.cancelGesture();
        return Action::redraw;
    }
    const bool menuWasOpen = layerMenu_.open();
    layerMenu_.setViewport(size, statusHeight());
    if (layerMenu_.handle(event)) {
        interaction.cancelGesture();
        if (!menuWasOpen && layerMenu_.open()) {
            crosshair_.cancelGesture();
            piano_.cancel();
        }
        if (layerMenu_.takePackRequest()) packs_.show();
        return applyLayers(interaction);
    }

    if (event.type == SDL_KEYDOWN) {
        const auto key = event.key.keysym;
        if ((key.mod & KMOD_CTRL) && !(key.mod & (KMOD_SHIFT | KMOD_GUI | KMOD_ALT)) &&
            (key.sym == SDLK_u || key.sym == SDLK_o)) {
            auto& visible = key.sym == SDLK_u ? layers_.showUnits : layers_.showZoom;
            if (!event.key.repeat) visible = !visible;
            layerMenu_.setEntries(layers_.entries(options_));
            return Action::redraw;
        }
    }

#ifdef BBN_HAS_FEATURE_DATABASE
    if (!joinMap && geoInput(event, size)) return Action::redraw;
#endif
    if (!joinMap && hydroInput(event, size)) return Action::redraw;
    if (!joinMap && vesselInput(event, size)) return Action::redraw;
    // A pinch or drag that started on the map remains a map gesture,
    // even if its next finger lands on a piano key.
    if (!joinMap) {
        const auto previous = piano_.quilt();
        const auto input = piano_.handle(event, interaction.view().center);
        if (input.consumed) {
            interaction.cancelGesture();
            if (previous == piano_.quilt()) return Action::redraw;
            interaction.useChartScale(input.scale);
            resetInspection();
            return Action::quiltChanged;
        }
    }
    crosshair_.setViewport(size, statusHeight());
    if (!crosshair_.handle(event, renderer_, inspector_)) return Action::none;
    interaction.cancelGesture();
    return Action::redraw;
}

void ViewerUi::handlePick(Interaction::Action action, Point position) {
    switch (action) {
    case Interaction::Action::pick:
        if (!crosshair_.enabled()) inspector_.select(renderer_, position);
        break;
    case Interaction::Action::nextPick:
        if (!crosshair_.enabled()) inspector_.next(renderer_);
        break;
    case Interaction::Action::clearPick:
        resetInspection();
        break;
    case Interaction::Action::associations:
        if (inspector_.moreAssociations()) crosshair_.refreshInspection();
        break;
    default:
        break;
    }
}

bool ViewerUi::updateInspection() {
    if (!inspector_.update(renderer_)) return false;
    crosshair_.refreshInspection();
    return true;
}

void ViewerUi::invalidate(bool moved) {
    crosshair_.invalidate(renderer_, inspector_, moved);
}

void ViewerUi::resetInspection() {
    if (crosshair_.enabled()) invalidate(true);
    else inspector_.clear(renderer_);
}

void ViewerUi::updateAttribution(bool visible, const UiFrame& frame, bool community, unsigned depth) {
    constexpr auto attributionId = std::numeric_limits<OverlayId>::max();
    const auto logical = frame.logical;
    if (!visible) {
        if (attributionLayout_) {
            renderer_.applyUiBatch({{}, {attributionId}});
            attributionLayout_.reset();
        }
        return;
    }
    const Point position{8, std::max(12., logical.y - statusHeight() - (crosshair_.visible() ? 109 : 14) - piano_.height())};
    const auto maxWidth = logical.x - 16;
    const auto layout = std::tuple{position, maxWidth, community, depth, frame.palette};
    if (attributionLayout_ == layout) return;
    const auto ink = community && frame.palette == chart::ChartPalette::day
        ? chart::color(28, 45, 56) : chart::color(246, 249, 252);
    auto result = renderer_.applyUiBatch({{{attributionId,
        chart::OverlayAnnotation{position, depth == 4 ?
                                 "© OpenStreetMap · ODbL · OpenSeaMap · 2016 NN soundings · Cysewski et al. PANGAEA.898407 CC BY 4.0 · Not for navigation" :
                                 (depth & 4) ?
                                 "© OpenStreetMap · ODbL · OpenSeaMap · Mixed datums · 2016 NN survey · See source credits · Not for navigation" :
                                 depth == 8 ?
                                 "© OpenStreetMap · ODbL · OpenSeaMap · 2023 MSL grid contours · Keller et al. (2025) PANGAEA.972153 CC BY 4.0 · Not for navigation" :
                                 depth == 10 ?
                                 "© OpenStreetMap · ODbL · OpenSeaMap · MSL · Keller et al. (2025) PANGAEA.972152 / 972153 CC BY 4.0 · Not for navigation" :
                                 (depth & 8) ?
                                 "© OpenStreetMap · ODbL · OpenSeaMap · Mixed datums · See source credits · Not for navigation" :
                                 depth == 2 ?
                                 "© OpenStreetMap · ODbL · OpenSeaMap · 2023 MSL grid contours · Keller et al. (2025) PANGAEA.972152 CC BY 4.0 · Not for navigation" :
                                 depth == 3 ?
                                 "© OpenStreetMap · ODbL · OpenSeaMap · Rijkswaterstaat + Keller et al. PANGAEA.972152 CC BY 4.0 · Mixed datums · Not for navigation" :
                                 depth ?
                                 "© OpenStreetMap · ODbL · OpenSeaMap · Rijkswaterstaat · Partial depths · Not for navigation" :
                                 community && logical.x >= 520 ?
                                 "© OpenStreetMap contributors · ODbL · OpenSeaMap · Not for navigation · " + ui::tr("Depths unknown") :
                                 community ? "© OpenStreetMap · ODbL · Not for navigation" :
                                 logical.x >= 240 ? "© OpenStreetMap contributors · ODbL" :
                                 "© OpenStreetMap · ODbL", true, maxWidth},
        {ink, chart::color(8, 18, 24, 232), 1, 11},
        {.pickable = false, .zOrder = 89}}}, {}});
    if (result.rejected.empty()) attributionLayout_ = layout;
}

void ViewerUi::draw(UiFrame frame, const ActivePlan& plan) {
    if (auto batch = statusBar_.draw(frame.logical, frame.palette, frame.batchMode ? StatusContent{} : std::move(frame.status))) {
        if (!renderer_.applyUiBatch(std::move(*batch)).rejected.empty()) {
            renderer_.applyUiBatch(statusBar_.reject());
        }
    }
    crosshair_.setViewport(frame.logical, statusHeight());
    piano_.layout(frame.logical, statusHeight() + (crosshair_.visible() ? 96 : 0), frame.palette,
        !frame.batchMode && !frame.worldOverview && !frame.official && layers_.display.showsNautical() &&
        !menuOpen() && !crosshair_.detailsOpen());
    if (auto batch = piano_.draw()) {
        renderer_.applyOverlayBatch(std::move(batch->coverage));
        if (!renderer_.applyUiBatch(std::move(batch->ui)).rejected.empty()) {
            piano_.layout(frame.logical, 0, frame.palette, false);
            if (auto remove = piano_.draw()) {
                renderer_.applyOverlayBatch(std::move(remove->coverage));
                renderer_.applyUiBatch(std::move(remove->ui));
            }
        }
    }
    const bool community = layers_.display.showsNautical() && std::ranges::any_of(plan.charts,
        [](const auto& entry) { return chart::isCommunityChart(entry.chart->id()); });
    unsigned depth = 0;
    if (community) for (const auto& entry : plan.charts) {
        if (!chart::isCommunityChart(entry.chart->id())) continue;
        if (entry.chart->sourcePackageVersion.starts_with("hydro6-")) depth |= 1;
        if (entry.chart->sourcePackageVersion.starts_with("grid6-")) depth |= 2;
        if (entry.chart->sourcePackageVersion.starts_with("points6-")) depth |= 4;
        if (entry.chart->sourcePackageVersion.starts_with("syltgrid6-")) depth |= 8;
    }
    updateAttribution(community || (frame.osmBasemap && (layers_.display.layers & chart::basemapLayers) != 0),
                      frame, community, depth);
    indicators(frame, plan);
    drawHydro(frame);
    drawVessel(frame);
#ifdef BBN_HAS_FEATURE_DATABASE
    drawGeography(frame);
#endif
    crosshair_.draw(renderer_, inspector_);
    layerMenu_.setViewport(frame.logical, statusHeight());
    layerMenu_.draw(renderer_, !frame.batchMode);
    std::optional<GeoPoint> boat;
    if (const auto& p = vessel.state.position; p && (fix == navigation::Fix::recent ||
            fix == navigation::Fix::enhanced || fix == navigation::Fix::degraded)) {
        boat = GeoPoint{p->longitude, p->latitude};
    }
    packs_.draw(renderer_, frame.logical, frame.palette, frame.view, boat);
}

bool ViewerUi::presented() {
    const bool changed = crosshair_.presented(renderer_, inspector_);
    layerMenu_.presented(renderer_);
    piano_.presented(renderer_.unavailableUi());
    statusBar_.presented(renderer_.unavailableUi());
    if (traceStatus_) {
        auto next = statusBar_.content().describe();
        if (!statusHeight()) next = "Hidden";
        else if (statusBar_.expanded()) next = "Expanded | " + next;
        if (lastStatus_ != next) {
            lastStatus_ = std::move(next);
            std::osyncstream(std::clog) << "Viewer status | " << lastStatus_ << std::endl;
        }
    }
    return changed;
}

void ViewerUi::reportVisibility(const VisibilityReport& report, Point center) const {
    std::clog << "UI layer | generation " << report.uiGeneration << " | elements " << report.uiElements
              << " | limited " << report.resourceLimitedUi << " | rejected " << report.rejectedUiUpdates
              << " | status bar " << (!statusHeight() ? "off" : statusBar_.expanded() ? "expanded" : "on")
              << " | piano " << (!piano_.enabled() ? "off" : !piano_.height() ? "hidden" :
                  piano_.current(center) ? "current" : "updating")
              << " | layers panel " << (layerMenu_.open() ? "open" : "closed")
              << " | object details " << (crosshair_.detailsOpen() ? "open" : "closed") << '\n';
    std::clog << "Chart status | " << statusBar_.content().describe() << '\n';
}

} // namespace chart::app
