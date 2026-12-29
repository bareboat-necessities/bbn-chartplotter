/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include <chart_api/chart/language.hpp>
#include "navigation_layout.hpp"
#include "viewer_ui.hpp"
#ifdef CHART_API_CHART_QUERIES
#include "route/planner.hpp"
#endif

#include <algorithm>
#include <cstdlib>
#include <format>
#include <iostream>
#include <limits>
#include <syncstream>
#include <utility>

namespace chart::app {
using widgets::TouchControls;

ViewerUi::ViewerUi(chart_api::chart::Presentation& renderer, SelectionInspector& inspector, bool touchCrosshair,
                   ViewerLayers& layers, LayerMenuOptions options, TouchMode touchMode, chart_api::chart::Storage* storage)
    : renderer_(renderer), inspector_(inspector), layers_(layers), options_(options), crosshair_(touchCrosshair),
      packs_(options.offline, [storage](const auto& request, std::stop_token stop, std::ostream& log) {
          if (!storage) return chart_api::chart::Result<chart_api::chart::PackReport>{
              chart_api::chart::Error{chart_api::chart::ErrorCode::unavailable, "Pack storage unavailable"}};
          return storage->processPacks(request, stop, log);
      }, storage ? storage->noaaAgreement() : std::string_view{}), touchMode_(touchMode) {
    for (int i = 0; i < SDL_GetNumTouchDevices(); ++i)
        touchscreen_ |= SDL_GetTouchDeviceType(SDL_GetTouchDevice(i)) == SDL_TOUCH_DEVICE_DIRECT;
    traceStatus_ = std::getenv("CHART_API_STATUS_TRACE") != nullptr;
    layerMenu_.setEntries(layers_.entries(options_));
}

ViewerUi::Action ViewerUi::applyLayers(Interaction& interaction) {
    const auto changes = layerMenu_.takeChanges();
    if (changes.empty()) return Action::redraw;
    const auto previous = layers_;
    layers_.apply(changes, interaction.view());
    if (layers_.weather != previous.weather)
        (void)interaction.engine().layers().toggle(chart_api::chart::Layer::weather);
    measure_.setOpen(layers_.measure);
    if (layers_ == previous) return Action::redraw;

    layerMenu_.setEntries(layers_.entries(options_));
    if (layers_.providers == previous.providers && layers_.display == previous.display &&
        layers_.reliefStyle == previous.reliefStyle) return Action::redraw;
    const auto& display=layers_.display;
    renderer_.displayLayers(display.layers,display.nautical,static_cast<chart_api::chart::Units>(display.soundingUnit),
                            static_cast<chart_api::chart::Density>(display.visibility.mode),display.visibility.symbolDensity,
                            display.visibility.soundingDensity);
    if (layers_.reliefStyle != previous.reliefStyle) interaction.setReliefStyle(layers_.reliefStyle);
    const bool providersChanged = layers_.providers.charts != previous.providers.charts;
    if (providersChanged && !piano_.quilt()->reference.empty() &&
        !layers_.providers.charts.includesCell(piano_.quilt()->reference)) {
        piano_.releaseReference();
    }
    resetInspection();
    return providersChanged ? Action::providersChanged : Action::redraw;
}

#ifdef CHART_API_CHART_QUERIES
void ViewerUi::openRoutes(chart_api::chart::Engine& engine) {
    measure_.setOpen(false);
    layers_.measure=false;
    layerMenu_.setEntries(layers_.entries(options_));
    planner->show(engine);
}
#endif

bool ViewerUi::measureInput(const SDL_Event& event, Interaction& interaction) {
    const bool consumed = measure_.handle(event, presentationView(interaction.view(), layers_.display));
#ifdef CHART_API_CHART_QUERIES
    if (planner && measure_.takeRoute()) planner->convert(interaction.engine(),measure_.points());
#endif
    if (layers_.measure != measure_.open()) {
        layers_.measure = measure_.open();
        layerMenu_.setEntries(layers_.entries(options_));
    }
    if (measure_.capturing()) {
        interaction.cancelGesture();
        piano_.cancel();
        crosshair_.cancelGesture();
    }
    return consumed;
}

bool ViewerUi::chartCovered() const {
    return menuOpen() || crosshair_.detailsOpen() || statusBar_.expanded() || touch_.menuOpen();
}

void ViewerUi::uncoverChart(Interaction& interaction) {
    SDL_Event escape{};
    escape.type = SDL_KEYDOWN;
    escape.key.keysym.sym = SDLK_ESCAPE;
    packs_.hide();
#ifdef CHART_API_CHART_QUERIES
    search.clear();
#endif
    if (layerMenu_.open()) layerMenu_.handle(escape);
    touch_.handle(escape);
    statusBar_.handle(escape);
    if (crosshair_.detailsOpen()) crosshair_.handle(escape, renderer_, inspector_);
    selectedStation.reset();
    timeMinutes = 0;
    layers_.geoPanel = layers_.measure = layers_.follow = false;
    measure_.setOpen(false);
    layerMenu_.setEntries(layers_.entries(options_));
    interaction.cancelGesture();
    piano_.cancel();
    crosshair_.cancelGesture();
}

bool ViewerUi::mobInput(const SDL_Event& event, Interaction& interaction) {
    // The menu may have opened after the last frame, over the button.
    if (!ManOverboard::shortcut(event) && !mob_.capturing() && (chartCovered() || touch_.keypadOpen())) return false;
    if (!mob_.handle(event)) return false;
    interaction.cancelGesture();
    piano_.cancel();
    crosshair_.cancelGesture();
    measure_.cancel();
    return true;
}

bool ViewerUi::magnify(const SDL_Event& event) {
    if (event.type != SDL_KEYDOWN) return false;
    const auto [key, mod] = std::pair{event.key.keysym.sym, event.key.keysym.mod};
    if (!(mod & KMOD_CTRL) || (mod & (KMOD_GUI | KMOD_ALT))) return false;
    // Drop separate sizes, so that everything visibly follows the key.
    auto& size = layers_.magnification;
    switch (key) {
    case SDLK_EQUALS:
    case SDLK_PLUS:
    case SDLK_KP_PLUS: size = {stepMagnification(size.factor, true)}; break;
    case SDLK_MINUS:
    case SDLK_KP_MINUS: size = {stepMagnification(size.factor, false)}; break;
    case SDLK_0:
    case SDLK_KP_0: size = {}; break;
    case SDLK_m: size = {cycleMagnification(size.factor)}; break; // The tile of the touch menu.
    default: return false;
    }
    layerMenu_.setEntries(layers_.entries(options_));
    return true;
}

ViewerUi::Action ViewerUi::handle(const SDL_Event& event, Point size, Interaction& interaction) {
    if (event.type == SDL_FINGERDOWN && event.tfinger.touchId != SDL_MOUSE_TOUCHID) touchscreen_ = true;
    // Before everything else, even a gesture that is under way.
    if (mobInput(event, interaction)) {
#ifdef CHART_API_CHART_QUERIES
        if(planner) planner->cancel();
#endif
        return Action::redraw;
    }
    if (!menuOpen() && !touch_.menuOpen() && !measure_.open() && !mob_.active() &&
        !touch_.keypadOpen() && weather.handle(event, size)) return Action::redraw;
#ifdef CHART_API_CHART_QUERIES
    const auto routePointer=widgets::pointerEvent(event,size);
    const bool touchingButtons=routePointer && routePointer->phase==widgets::PointerEvent::Phase::down &&
        widgets::contains(touch_.buttons(),routePointer->position) && !interaction.navigating();
    if (planner && !touchingButtons && !touch_.capturing() && !chartCovered() && !measure_.open() && !mob_.active() &&
        planner->handle(interaction.engine(), event, size, interaction.navigating())) {
        interaction.cancelGesture();
        piano_.cancel();
        crosshair_.cancelGesture();
        if(std::exchange(planner->chartData,false)) packs_.showViewport();
        return Action::redraw;
    }
#endif
    if (magnify(event)) return Action::magnified;
    if (event.type == SDL_WINDOWEVENT) measureInput(event, interaction);
#ifdef CHART_API_CHART_QUERIES
    // Escape ends the ruler before the search that it may start from.
    const bool ruler = event.type == SDL_KEYDOWN && event.key.keysym.sym == SDLK_ESCAPE && measure_.open() && !search.open();
    if (!packs_.open() && !ruler && search.handle(event, size)) {
        interaction.cancelGesture();
        piano_.cancel();
        crosshair_.cancelGesture();
        measure_.cancel();
        if (search.takePackRequest()) packs_.showViewport();
        return Action::redraw;
    }
#endif
    if (packs_.handle(event, size)) {
        if (event.type < SDL_USEREVENT) {
            interaction.cancelGesture();
            piano_.cancel();
            crosshair_.cancelGesture();
            measure_.cancel();
        }
        return Action::redraw;
    }
    // A touch menu can open between drawing the prompt and the next tap.
    if (hintArea_ && canSuggestPacks()) {
        auto p=widgets::pointerEvent(event,size);
        if(p && p->phase==widgets::PointerEvent::Phase::down && p->primary() &&
           widgets::contains(*hintArea_,p->position)) {
            if(p->position.x>=hintArea_->east-52) dismissed_=true;
            else packs_.showViewport();
            interaction.cancelGesture();
            return Action::redraw;
        }
    }
    // Extra fingers must not reach any other control before the first one lifts.
    if (measure_.capturing() && event.type != SDL_KEYDOWN && measureInput(event, interaction)) return Action::redraw;
    const bool joinMap = interaction.navigating() &&
        (event.type == SDL_FINGERDOWN || event.type == SDL_MOUSEBUTTONDOWN);
    if (touch_.handle(event, joinMap)) {
        interaction.cancelGesture();
        piano_.cancel();
        crosshair_.cancelGesture();
        return Action::redraw;
    }
    if (!joinMap && statusBar_.handle(event)) {
        if (statusBar_.takePackRequest()) packs_.show();
        piano_.cancel();
        crosshair_.cancelGesture();
        return Action::redraw;
    }
    const bool menuWasOpen = layerMenu_.open();
    layerMenu_.setTouch(touchActive());
    layerMenu_.setButtonScale(buttonScale_);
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
        if (key.sym == SDLK_g && !(key.mod & (KMOD_CTRL | KMOD_SHIFT | KMOD_GUI | KMOD_ALT))) {
            if (!event.key.repeat) layers_.graticule = !layers_.graticule;
            layerMenu_.setEntries(layers_.entries(options_));
            return Action::redraw;
        }
    }

    if (!joinMap && measureInput(event, interaction)) return Action::redraw;
    bool found = false; // The pointer is on one of the objects of a search.
#ifdef CHART_API_CHART_QUERIES
    if (!mob_.placing()) {
        // A route can lead to an object that was found.
        if (!routeHeight && search.tap(event, size, interaction.navigating())) {
            interaction.cancelGesture();
            crosshair_.cancelGesture();
            return Action::redraw;
        }
        const auto pointer = widgets::pointerEvent(event, size);
        found = pointer && search.covers(pointer->position);
    }
#endif
#ifdef CHART_API_HAS_FEATURE_DATABASE
    if (!joinMap && geoInput(event, size)) return Action::redraw;
#endif
    // A tap that sets the mark can land on a station.
    if (!joinMap && !mob_.placing() && !found && hydroInput(event, size)) return Action::redraw;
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
#ifdef CHART_API_CHART_QUERIES
    if (planner && !chartCovered() && !measure_.open() && !mob_.active() &&
        planner->chartTap(event, size, interaction.navigating())) {
        interaction.cancelGesture();
        crosshair_.cancelGesture();
        return Action::redraw;
    }
#endif
    crosshair_.setViewport(size, statusHeight());
    // Esc would otherwise close the viewer, and the mark with it.
    if (!crosshair_.handle(event, renderer_, inspector_)) return mob_.escape(event) ? Action::redraw : Action::none;
    interaction.cancelGesture();
    return Action::redraw;
}

void ViewerUi::handlePick(Interaction::Action action, Point position, bool finger) {
    switch (action) {
    case Interaction::Action::pick:
        if (mob_.place(position)) break;
        if (!crosshair_.enabled()) inspector_.select(renderer_, position, finger);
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
    if (moved) inspector_.viewMoved();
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
    const double inset = layers_.graticule && layers_.graticuleFrame ? graticuleBand - 2 : 0; // Clear of the scale frame.
    const auto found = searchPanel();
    const double left = found.valid() ? found.east + 8 : 8 + inset;
    const Point position{left, std::max(12., logical.y - inset - statusHeight() - (crosshair_.visible() ? 109 : 14) -
                                       piano_.height() - mob_.height() - searchHeight() - measure_.height())};
    const auto maxWidth = logical.x - left - 8 - inset;
    const auto layout = std::tuple{position, maxWidth, community, depth, frame.palette};
    if (attributionLayout_ == layout) return;
    const auto ink = community && frame.palette == chart::ChartPalette::day
        ? chart::color(28, 45, 56) : chart::color(246, 249, 252);
    auto result = renderer_.applyUiBatch({{{attributionId,
        chart::OverlayAnnotation{position, depth ?
                                 "© OpenStreetMap · ODbL · OpenSeaMap · Partially surveyed · Not for navigation · See source credits" :
                                 community && logical.x >= 520 ?
                                 "© OpenStreetMap contributors · ODbL · OpenSeaMap · Not for navigation · " + ui::tr("Depths unknown") :
                                 community ? "© OpenStreetMap · ODbL · Not for navigation" :
                                 logical.x >= 240 ? "© OpenStreetMap contributors · ODbL" :
                                 "© OpenStreetMap · ODbL", true, maxWidth},
        {ink, chart::color(8, 18, 24, 232), 1, 11},
        {.pickable = false, .zOrder = 89}}}, {}});
    if (result.rejected.empty()) attributionLayout_ = layout;
}

void ViewerUi::drawMeasure(const UiFrame& frame) {
    const auto size = frame.logical;
    const NavigationLayout box(size.x, layers_.gps, layers_.compass);
    MeasureTool::Frame next{.size = size, .view = frame.view, .palette = frame.palette,
        .bottom = chartBottom(size),
        .allow = !frame.batchMode && !menuOpen() && !crosshair_.detailsOpen() && !statusBar_.expanded()};
    // Panels of the geography and tide controls, which can reach the right edge.
    std::vector<Bounds> panels;
    for (const auto& panel : {geographyPanel(size), stationPanel(size)})
        if (panel.valid()) panels.push_back(panel);
    std::vector<Bounds> badges;
    if (layers_.display.showsNautical()) {
        if (layers_.showUnits) badges.push_back({box.right - 190, box.unitsTop(), box.right, box.unitsTop() + 36});
        if (layers_.showZoom) badges.push_back({10, 6, 280, 36});
    }
    if (const auto notice = portrayalNotice(size); notice.valid()) badges.push_back(notice);
    const auto fits = [&](const Bounds& area) {
        const auto covers = [&](const Bounds& other) { return other.intersects(area); };
        return area.west >= 4 && area.north + 4 <= next.bottom &&
            std::ranges::none_of(panels, covers) && std::ranges::none_of(badges, covers);
    };
    const auto side = buttonSide(size);
    const Bounds below{box.right - side, box.rulerTop(), box.right, box.rulerTop() + side};
    const Bounds beside{box.left - 8 - side, box.top, box.left - 8, box.top + side};
    // The scale badge can reach the place beside the compass.
    const Bounds lower{beside.west, 40, beside.east, 40 + side};
    for (const auto& place : {below, beside, lower}) {
        if (!fits(place)) continue;
        next.button = place;
        break;
    }
    next.obstacles = std::move(panels);
    next.obstacles.insert(next.obstacles.end(), badges.begin(), badges.end());
    if (box.left < box.right) next.obstacles.push_back({box.left, box.top, box.right, box.top + 70});
    if (mob_.button().valid()) next.obstacles.push_back(mob_.button());
    const auto paint = [&] {
        auto batch = measure_.draw();
        if (!batch) return true;
        const auto chart = renderer_.applyOverlayBatch(std::move(batch->chart));
        if (!chart.rejected.empty()) renderer_.applyOverlayBatch(measure_.reject(chart.rejected));
        return renderer_.applyUiBatch(std::move(batch->ui)).rejected.empty();
    };
#ifdef CHART_API_CHART_QUERIES
    next.routes=planner;
    if (planner && planner->open() && !measure_.open()) next.button={};
#endif
    measure_.layout(next);
#ifdef CHART_API_CHART_QUERIES
    if (planner) {
        auto space=next;
        space.bottom-=attributionLayout_ ? 18 : 0;
        space.allow &= !measure_.open() && !touch_.menuOpen() && !mob_.active();
        planner->layout(renderer_,space);
        routeHeight=planner->height();
    }
#endif
    if (!paint()) {
        next.allow = false;
        measure_.layout(std::move(next));
        paint();
    }
}

void ViewerUi::layoutMob(const UiFrame& frame, bool keypad) {
    mob_.layout({.size = frame.logical, .view = frame.view, .palette = frame.palette,
                 .bottom = chartBottom(frame.logical) + mob_.height() + searchHeight(), .buttonScale = buttonScale_,
                 .allow = !frame.batchMode && !keypad && !chartCovered()});
}

void ViewerUi::drawMob(const UiFrame& frame) {
    const auto size = frame.logical;
    const auto side = buttonSide(size);
    const auto buttons = touch_.buttons(), ruler = measure_.button();
    const auto bottom = chartBottom(size) - routeHeight - measure_.height() - (attributionLayout_ ? 18 : 0) - 8;
    const auto at = [&](double west, double north) { return Bounds{west, north - side, west + side, north}; };
    // Lower left, across from the zoom buttons. An open panel there moves it, but never hides it.
    const auto usual = at(10, bottom);
    std::vector<Bounds> places{usual}, panels;
    for (const auto& panel : {geographyPanel(size), stationPanel(size), searchPanel()}) {
        if (!panel.valid()) continue;
        panels.push_back(panel);
        places.push_back(at(panel.east + 8, bottom));
    }
    if (buttons.valid()) {
        places.push_back(at(buttons.east - side, buttons.south - 8));
        panels.push_back(buttons);
    }
    if (ruler.valid()) panels.push_back(ruler);
    const auto free = std::ranges::find_if(places, [&](const Bounds& place) {
        return place.east <= size.x - 4 && place.south >= 4 &&
            std::ranges::none_of(panels, [&](const Bounds& panel) { return panel.intersects(place); });
    });
    mob_.placeButton(free == places.end() ? usual : *free);
    if (auto batch = mob_.draw()) {
        const bool drawn = renderer_.applyOverlayBatch(std::move(batch->chart)).rejected.empty();
        if (!renderer_.applyUiBatch(std::move(batch->ui)).rejected.empty() || !drawn) mob_.reject();
    }
}

Bounds ViewerUi::freeChart(Point size) const {
    const NavigationLayout box(size.x, layers_.gps, layers_.compass);
    const auto buttons = touch_.buttons();
    const bool column = buttons.valid() && buttons.north - buttons.south > buttons.east - buttons.west;
    const Bounds whole{12, 12, size.x - 12, chartBottom(size) - (buttons.valid() && !column ? touchRowHeight(size) : 12)};
    if (box.left >= box.right) return {whole.west, whole.south, column ? buttons.west - 8 : whole.east, whole.north};
    // Below the GPS and compass, or beside them in a short window.
    const Bounds below{whole.west, box.top + 74, column ? buttons.west - 8 : whole.east, whole.north};
    return below.north - below.south >= 80 ? below : Bounds{whole.west, whole.south, box.left - 8, whole.north};
}

double ViewerUi::chartBottom(Point size) const {
    return size.y - statusHeight() - (crosshair_.visible() ? 96 : 0) - piano_.height() - mob_.height() - searchHeight();
}

Bounds ViewerUi::touchButtons(Point size) const {
    if (!buttonsActive()) return {};
    const NavigationLayout box(size.x, layers_.gps, layers_.compass);
    return TouchControls::buttonArea(size, box.rulerTop() + buttonSide(size) + 8,
                                     chartBottom(size) - (attributionLayout_ ? 18 : 0), buttonScale_);
}

bool ViewerUi::underTouchButtons(Point size, double east) const {
    const auto buttons = touchButtons(size);
    return buttons.valid() && east > buttons.west;
}

bool ViewerUi::touchActive() const {
    return touchMode_ == TouchMode::automatic ? touchscreen_ : touchMode_ == TouchMode::on;
}

bool ViewerUi::buttonsActive() const {
    return touchMode_ != TouchMode::off;
}

std::vector<TouchControls::Tile> ViewerUi::touchMenu(const UiFrame& frame) const {
    using ui::tr;
    using Tile = TouchControls::Tile;
    enum Group { panels, switches, settings, session };
    std::vector<Tile> tiles;
    const auto panel = [&](SDL_Keycode key, Uint16 modifiers, std::string_view title, std::string symbol, Group group) {
        tiles.push_back({.key = key, .modifiers = modifiers, .title = tr(title), .symbol = std::move(symbol),
                         .group = group, .named = true});
    };
    // Switches light up and settings show their value, so neither needs words on the tile.
    const auto toggle = [&](SDL_Keycode key, Uint16 modifiers, std::string_view title, bool on, std::string symbol,
                            bool enabled = true) {
        tiles.push_back({.key = key, .modifiers = modifiers, .title = tr(title), .enabled = enabled, .stay = true,
                         .symbol = std::move(symbol), .state = tr(on ? "On" : "Off"), .on = on, .group = switches});
    };
    const auto metres = [](double value) { return std::format("{:.6g} m", value); };
    const auto& display = layers_.display;
    const bool native = !frame.official;

    panel(SDLK_l, KMOD_LSHIFT, "Layers", "chart-layers", panels);
#ifdef CHART_API_CHART_QUERIES
    panel(SDLK_f, KMOD_LCTRL, "Search", "search", panels);
    panel(SDLK_q, KMOD_LCTRL | KMOD_LALT, "Routes", "route", panels);
#endif
    panel(SDLK_F4, 0, "Weather", "current", panels);
    panel(SDLK_m, 0, "Measure distance", "measure-google", panels);
    panel(SDLK_k, KMOD_LCTRL, "Chart packs", "chart-management-proposal", panels);

    toggle(SDLK_SPACE, 0, "Follow vessel", following(), "sensor-gps-full", vessel.state.position.has_value());
    toggle(SDLK_c, 0, "Center cursor", crosshair_.enabled(), "center-iec");
    toggle(SDLK_t, KMOD_LCTRL, "Tide stations", layers_.tides, "tide");
    toggle(SDLK_c, KMOD_LCTRL, "Current stations", layers_.currents, "current");
#ifdef CHART_API_HAS_FEATURE_DATABASE
    toggle(SDLK_g, KMOD_LCTRL, "Geographic information", layers_.geoPanel, "chart-info");
#endif
    toggle(SDLK_b, KMOD_LCTRL, "Chart keys", piano_.enabled(), "chart-grid-iec");
    toggle(SDLK_s, KMOD_LCTRL, "Status bar", statusBar_.enabled(), "screen-split-bottom");
    toggle(SDLK_F11, 0, "Full screen", frame.touch.fullscreen,
           frame.touch.fullscreen ? "screen-full-exit-google" : "screen-full-google");

    const auto palette = frame.palette == ChartPalette::day    ? std::pair{"Day", "palette-day-bright"}
                         : frame.palette == ChartPalette::dusk ? std::pair{"Dusk", "palette-dusk"}
                                                               : std::pair{"Night", "palette-night"};
    tiles.push_back({.key = SDLK_p, .title = tr("Colors"), .stay = true, .symbol = palette.second,
                     .state = tr(palette.first), .group = settings});
    const auto detail = display.visibility.mode == DeclutterMode::overview   ? std::pair{"Reduced", "●○○"}
                        : display.visibility.mode == DeclutterMode::standard ? std::pair{"Standard", "●●○"}
                                                                             : std::pair{"Full", "●●●"};
    tiles.push_back({.key = SDLK_d, .title = tr("Detail"), .value = detail.second, .enabled = native, .stay = true,
                     .symbol = "chart-display-settings-iec", .state = tr(detail.first), .group = settings});
    const auto units = display.soundingUnit == SoundingUnit::feet      ? std::pair{"FEET", "ft"}
                       : display.soundingUnit == SoundingUnit::fathoms ? std::pair{"FATHOMS", "fm"}
                                                                       : std::pair{"METERS", "m"};
    tiles.push_back({.key = SDLK_u, .title = tr("Sounding units"), .value = units.second, .stay = true,
                     .symbol = "chart-spot-soundings-iec", .state = tr(units.first), .group = settings});
    tiles.push_back({.key = SDLK_m, .modifiers = KMOD_LCTRL, .title = tr("Magnification"),
                     .value = std::format("{:.0f}%", layers_.magnification.factor * 100), .stay = true,
                     .symbol = "search", .group = settings});
    tiles.push_back({.key = SDLK_F7, .title = tr("Safety contour"), .value = metres(frame.touch.safetyContour),
                     .enabled = frame.touch.safety, .symbol = "chart-safety-countour-on-proposal", .group = settings});
    tiles.push_back({.key = SDLK_F8, .title = tr("Safety depth"), .value = metres(frame.touch.safetyDepth),
                     .enabled = frame.touch.safety, .symbol = "chart-safety-depth-proposal", .group = settings});
    tiles.push_back({.key = SDLK_r, .title = tr("North up"), .symbol = "heading-n-up-proposal", .group = settings});
    tiles.push_back({.key = SDLK_HOME, .title = tr("Starting view"), .symbol = "home", .group = settings});
    if (const auto original = frame.touch.originalRaster)
        tiles.push_back({.key = SDLK_o, .title = tr("Original sheet"), .stay = true, .symbol = "chart-paper-symbol-iec",
                         .state = tr(*original ? "On" : "Off"), .on = *original, .group = settings});

    panel(SDLK_F6, 0, "Settings", "settings-iec", session);
    panel(SDLK_UNKNOWN, 0, "Exit", "sign-exit", session);
    // The sheet covers the button on the chart. The last tile of a row is the widest.
    panel(SDLK_SPACE, KMOD_LCTRL, "Man overboard", "alarm-pob", session);
    return tiles;
}

void ViewerUi::drawTouch(const UiFrame& frame, std::string editor) {
    const auto size = frame.logical;
    // Without a touchscreen, numbers are typed on the keyboard. The buttons would
    // type into the editor, so they make way for it.
    const bool active = buttonsActive() && !frame.batchMode && (editor.empty() || touchActive());
    const NavigationLayout box(size.x, layers_.gps, layers_.compass);
    const auto ruler = measure_.button();
    TouchControls::Frame next{.size = size, .palette = frame.palette,
        .top = std::max(box.rulerTop(), ruler.valid() ? ruler.north : 0) + 8,
        .bottom = chartBottom(size) - routeHeight - (attributionLayout_ ? 18 : 0),
        .sheetBottom = size.y - statusHeight(),
        .buttonScale = buttonScale_,
        .magnification = layers_.magnification.factor,
        .allow = active && !menuOpen() && !crosshair_.detailsOpen(),
        .zoom = routeHeight < 140 && !measure_.open() && !statusBar_.expanded(),
        .labels = {ui::tr("Menu"), ui::tr("Cancel"), ui::tr("Apply"), ui::tr("Hold for details")}};
    // An open panel can reach under the buttons on a narrow screen.
    for (const auto& panel : {geographyPanel(size), stationPanel(size)})
        if (panel.valid() && underTouchButtons(size, panel.east)) next.top = std::max(next.top, panel.north);
    if (next.allow) {
        next.tiles = touchMenu(frame);
        next.editor = std::move(editor);
    }
    touch_.layout(std::move(next));
    if (auto batch = touch_.draw(); batch && !renderer_.applyUiBatch(std::move(*batch)).rejected.empty())
        renderer_.applyUiBatch(touch_.reject());
}

void ViewerUi::draw(UiFrame frame, const chart_api::chart::StackSummary& plan) {
    auto editor = frame.status.editor;
    const bool editingSafety = !editor.empty();
    if (auto batch = statusBar_.draw(frame.logical, frame.palette, frame.batchMode ? StatusContent{} : std::move(frame.status))) {
        if (!renderer_.applyUiBatch(std::move(*batch)).rejected.empty()) {
            renderer_.applyUiBatch(statusBar_.reject());
        }
    }
    crosshair_.setViewport(frame.logical, statusHeight());
    piano_.setTouch(touchActive());
    piano_.layout(frame.logical, statusHeight() + (crosshair_.visible() ? 96 : 0), frame.palette,
        !frame.batchMode && !frame.worldOverview && !frame.official && layers_.display.showsNautical() &&
        !menuOpen() && !crosshair_.detailsOpen() &&
        // The panel that leads back to a person needs the room in a short window.
        !(mob_.active() && frame.logical.y < 480));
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
    layoutMob(frame, !editor.empty() && touchActive());
    // The frame ends above the bars that fill the width of the window. The
    // narrower piano floats over it, so that it does not move the frame.
    renderer_.grid(layers_.graticule ? std::optional{static_cast<chart_api::chart::Palette>(frame.palette)} : std::nullopt,
                   statusHeight() + (crosshair_.visible() ? 96 : 0), layers_.graticuleFrame);
    nightDrawn_.reset();
    if (layers_.nightShadow && nightShadowStrength(frame.view, frame.logical) > 0) nightDrawn_ = utcNow();
    renderer_.setNightShadow(nightDrawn_ ? std::optional{subsolarPoint(*nightDrawn_)} : std::nullopt);
    basicPortrayal_ = !frame.batchMode && !frame.worldOverview && !frame.official && layers_.display.showsNautical() &&
        std::ranges::any_of(plan.charts, [](const auto& entry) { return entry.basicSymbols; });
    drawMeasure(frame);
    const bool community = layers_.display.showsNautical() && std::ranges::any_of(plan.charts,
        [](const auto& entry) { return entry.community; });
    unsigned depth = 0;
    if (community && std::ranges::any_of(plan.charts, &chart_api::chart::PaintedChart::communityDepth)) depth = 1;
    updateAttribution(community || (frame.osmBasemap && (layers_.display.layers & chart::basemapLayers) != 0),
                      frame, community, depth);
    indicators(frame, plan);
    drawTouch(frame, std::move(editor));
    drawMob(frame);
    drawHydro(frame);
    drawVessel(frame);
#ifdef CHART_API_HAS_FEATURE_DATABASE
    drawGeography(frame);
#endif
    crosshair_.draw(renderer_, inspector_);
    layerMenu_.setTouch(touchActive());
    layerMenu_.setButtonScale(buttonScale_);
    layerMenu_.setViewport(frame.logical, statusHeight());
    layerMenu_.draw(renderer_, !frame.batchMode);
    std::optional<GeoPoint> boat;
    if (const auto& p = vessel.state.position; p && (fix == navigation::Fix::recent ||
            fix == navigation::Fix::enhanced || fix == navigation::Fix::degraded)) {
        boat = GeoPoint{p->longitude, p->latitude};
    }
    if (piano_.centerChart(frame.view.center)) dismissed_ = false;
    if (canSuggestPacks() && !frame.batchMode && !frame.worldOverview && !frame.official &&
        !frame.coveragePending && plan.pending.empty() && piano_.missingCoverage(frame.view.center) &&
        frame.logical.x >= 400 && frame.logical.y >= 320 && layers_.display.showsNautical()) {
        auto x=frame.logical.x/2, a=std::min(234.,x-8), y=frame.logical.y-statusHeight()-110;
        hintArea_=Bounds{x-a,y,x+a,y+56};
        auto paint=hint_.painter();
        paint.box(*hintArea_,{0,color(18,47,63),0},190,8);
        paint.text({x-24,y+15},ui::tr("Detailed charts are unavailable for this area."),2*a-60,14,color(238,247,249),191);
        paint.text({x-24,y+39},ui::tr("Find available chart packs"),2*a-60,16,color(103,223,215),191);
        paint.text({x+a-26,y+28},"×",40,23,color(238,247,249),191);
        renderer_.applyUiBatch(hint_.replace(std::move(paint)));
    } else if(hintArea_){
        hintArea_.reset();
        renderer_.applyUiBatch(hint_.clear());
    }
    drawSearch(frame, boat);
    packs_.draw(renderer_, frame.logical, frame.palette, frame.view, boat);
    if (weather.engine && layers_.weather != weather.engine->layers().status(chart_api::chart::Layer::weather).requested) {
        layers_.weather = !layers_.weather;
        layerMenu_.setEntries(layers_.entries(options_));
    }
    weather.draw(renderer_, frame, freeChart(frame.logical), boat,
                 !frame.batchMode && !editingSafety && !menuOpen() && !touch_.menuOpen() && !mob_.active() &&
                 !measure_.open() && !routeHeight && !statusBar_.expanded() && !crosshair_.detailsOpen());
}

void ViewerUi::drawSearch([[maybe_unused]] const UiFrame& frame, [[maybe_unused]] std::optional<GeoPoint> boat) {
#ifdef CHART_API_CHART_QUERIES
    const auto size = frame.logical;
    auto free = freeChart(size);
    free.north += searchHeight();
    // The buttons come back when the page of the search makes room for them.
    const auto buttons = touchButtons(size);
    if (buttons.valid() && buttons.north - buttons.south > buttons.east - buttons.west)
        free.east = std::min(free.east, buttons.west - 8);
    const auto room = std::pair(searchHeight(), searchPanel());
    search.layout({.size = size, .view = presentationView(frame.view, layers_.display), .palette = frame.palette, .boat = boat,
                   .free = free, .bottom = chartBottom(size) + searchHeight(),
                   // Somebody in the water needs the room and the attention.
                   .allow = !frame.batchMode && !mob_.active() && !layerMenu_.open() && !packs_.open() && !touch_.menuOpen() &&
                       !crosshair_.detailsOpen() && !statusBar_.expanded(),
                   .list = !routeHeight && !measure_.open() && !geographyPanel(size).valid() && !stationPanel(size).valid(),
                   .touch = touchActive(), .feet = layers_.display.soundingUnit == SoundingUnit::feet ||
                       layers_.display.soundingUnit == SoundingUnit::fathoms});
    search.draw(renderer_);
    // Everything else in this frame still keeps clear of the old place.
    searchMoved_ = room != std::pair(searchHeight(), searchPanel());
#endif
}

bool ViewerUi::presented() {
    bool changed = crosshair_.presented(renderer_, inspector_);
    changed |= std::exchange(searchMoved_, false);
    layerMenu_.presented(renderer_);
    piano_.presented(renderer_.unavailableUi());
    changed |= measure_.presented(renderer_.unavailableUi());
    mob_.presented(renderer_.unavailableUi());
    touch_.presented(renderer_.unavailableUi());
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
              << " | basic portrayal notice " << (indicators_ && std::get<Bounds>(*indicators_).valid() ? "shown" : "hidden")
              << " | layers panel " << (layerMenu_.open() ? "open" : "closed")
              << " | object details " << (crosshair_.detailsOpen() ? "open" : "closed") << '\n';
    std::clog << "Chart status | " << statusBar_.content().describe() << '\n';
}

} // namespace chart::app
