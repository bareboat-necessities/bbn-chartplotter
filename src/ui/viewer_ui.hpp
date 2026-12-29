/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once
#include <chart_api/chart/presentation.hpp>


#include <chart_api/chart/environment.hpp>
#include <chart_api/chart/daylight.hpp>
#include <chart_api/chart/orientation.hpp>

#include <chart_api/chart/indicators.hpp>
#include "chart_piano.hpp"
#include "man_overboard.hpp"
#include "measure_tool.hpp"
#include "pack_manager.hpp"
#ifdef CHART_API_CHART_QUERIES
#include "search/object_search.hpp"
#endif
#include "selection_inspector.hpp"
#include "status_bar.hpp"
#include "touch_crosshair.hpp"
#include "touch_mode.hpp"
#include "viewer_interaction.hpp"
#include "viewer_layers.hpp"
#include "weather/panel.hpp"
#include "../ui_widgets/overlay_painter.hpp"
#include "../ui_widgets/touch_controls.hpp"

#include <limits>
#include <optional>
#include <tuple>

namespace chart::app {
using chart_api::chart::VisibilityReport;
using chart_api::chart::graticuleBand;

// Main-thread controls share one screen-space layer. Only the piano's geographic
// coverage preview and the selected feature highlight belong to the map.
class RoutePlanner;
class ViewerUi {
public:
    ViewerUi(chart_api::chart::Presentation& renderer, SelectionInspector& inspector, bool touchCrosshair,
             ViewerLayers& layers, LayerMenuOptions options, TouchMode touchMode = TouchMode::automatic,
             chart_api::chart::Storage* storage = nullptr);

    // The viewer supplies the active chart stack and consumes the resulting quilt.
    WeatherPanel weather;
    bool suggestPacks{};
#ifdef CHART_API_CHART_QUERIES
    RoutePlanner* planner{};
    void openRoutes(chart_api::chart::Engine&);
    ObjectSearch search;
#endif
    double routeHeight{};
    [[nodiscard]] ChartPiano& piano() { return piano_; }
    [[nodiscard]] const MeasureTool& measure() const { return measure_; }
    [[nodiscard]] const ManOverboard& manOverboard() const { return mob_; }
    [[nodiscard]] const widgets::TouchControls& touchControls() const { return touch_; }
    // Continues with the mark of an earlier session.
    void restoreManOverboard(const ManOverboardMark& mark) { mob_.restore(mark); }
    // The user moved the chart, which then no longer follows the boat and the mark.
    void releaseManOverboard() { mobFramed_ = false; }
    [[nodiscard]] bool wantsStatus() const { return statusBar_.enabled() || traceStatus_; }
    [[nodiscard]] double statusHeight() const { return statusBar_.height(); }
    [[nodiscard]] bool menuOpen() const { return layerMenu_.open() || packs_.open() || searching(); }
    void setAutoRelief(bool enabled) { packs_.setAutoRelief(enabled); }
    void setAgreement(bool accepted, std::function<void()> remember) { packs_.setAgreement(accepted, std::move(remember)); }
    bool pollPacks() { return packs_.tick(); }
    bool packsWaiting() const { return packs_.waiting(); }
    [[nodiscard]] bool waiting() const { return crosshair_.waiting(); }
    // The night shadow is in view and moves with the time.
    [[nodiscard]] bool nightShown() const { return nightDrawn_.has_value(); }
    [[nodiscard]] std::string_view inspection() const {
        // The center cursor already has its own two-line inspection toolbar.
        return crosshair_.enabled() ? std::string_view{} : std::string_view{inspector_.label()};
    }

#ifdef CHART_API_HAS_FEATURE_DATABASE
    chart_api::chart::Environment* contexts{};
    Uint32 geoEvent{};
    bool geoPainted{};
    widgets::OverlayBlock geoOverlays{std::numeric_limits<OverlayId>::max() - 7000};
    chart_api::chart::Context tab{};
    void drawGeography(const UiFrame&);
    bool geoInput(const SDL_Event&, Point);
    [[nodiscard]] Bounds geographyPanel(Point size) const;
#else
    [[nodiscard]] Bounds geographyPanel(Point) const { return {}; }
#endif
    chart_api::chart::Environment* water{};
    Uint32 waterEvent{};
    void drawHydro(const UiFrame&);
    bool hydroInput(const SDL_Event&, Point);
    // Boxes of the open panels. Empty while they are closed or do not fit.
    [[nodiscard]] Bounds stationPanel(Point size) const;
    struct Marker { Point point; std::string id; int bin; hydro::Product product; bool eventsOnly{}; };
    std::vector<Marker> markers;
    std::optional<Marker> selectedStation;
    int timeMinutes{}, hoursShown{24};
    bool hydroPainted{};
    widgets::OverlayBlock hydroOverlays{std::numeric_limits<OverlayId>::max() - 8000};
    bool stationLocal{};
    navigation::Snapshot vessel{};
    navigation::Fix fix{};
    navigation::Orientation orientation{};
    bool following() const { return layers_.follow; }
    void suspendFollow();
    bool tick(Interaction&, const navigation::NavigationState*, bool& moved);
    // magnified is a key that sets every size, even if nothing changes for this run.
    enum class Action { none, redraw, magnified, providersChanged, quiltChanged };
    [[nodiscard]] Action handle(const SDL_Event& event, Point size, Interaction& interaction);
    void handlePick(Interaction::Action action, Point position, bool finger = false);
    // The next key pressed on the touch controls.
    [[nodiscard]] std::optional<SDL_Event> takeInput() { return touch_.takeInput(); }
    [[nodiscard]] bool updateInspection();
    void invalidate(bool moved);
    // Size of the buttons without small text, in logical pixels of the magnified window.
    void setButtonScale(double scale) { buttonScale_ = scale; }
    void draw(UiFrame frame, const chart_api::chart::StackSummary& plan);
    [[nodiscard]] bool presented();
    void reportVisibility(const VisibilityReport& report, Point center) const;

private:
    Action applyLayers(Interaction& interaction);
    bool measureInput(const SDL_Event& event, Interaction& interaction);
    void drawMeasure(const UiFrame& frame);
    bool mobInput(const SDL_Event& event, Interaction& interaction);
    // Closes everything that covers the chart, like Esc in each panel.
    void uncoverChart(Interaction& interaction);
    // A menu or a full page of details is over the chart. The keypad covers it too, but
    // opens and closes only as a frame is drawn.
    [[nodiscard]] bool chartCovered() const;
    [[nodiscard]] bool searching() const {
#ifdef CHART_API_CHART_QUERIES
        return search.open();
#else
        return false;
#endif
    }
    // What the found objects take of the chart, at the bottom or at the side.
    [[nodiscard]] double searchHeight() const {
#ifdef CHART_API_CHART_QUERIES
        return search.height();
#else
        return 0;
#endif
    }
    [[nodiscard]] Bounds searchPanel() const {
#ifdef CHART_API_CHART_QUERIES
        return search.panel();
#else
        return {};
#endif
    }
    void drawSearch(const UiFrame& frame, std::optional<GeoPoint> boat);
    [[nodiscard]] bool canSuggestPacks() const {
        return routeHeight==0 && suggestPacks && !dismissed_ && !chartCovered() && !touch_.keypadOpen();
    }
    void layoutMob(const UiFrame& frame, bool keypad);
    void drawMob(const UiFrame& frame);
    // The part of the window without panels, for the boat and the mark.
    [[nodiscard]] Bounds freeChart(Point size) const;
    // Finger-sized panels and the keypad.
    [[nodiscard]] bool touchActive() const;
    // The zoom and menu buttons, which a mouse needs as well.
    [[nodiscard]] bool buttonsActive() const;
    bool magnify(const SDL_Event& event);
    [[nodiscard]] double buttonSide(Point size) const {
        return widgets::TouchControls::buttonSide(size, buttonScale_);
    }
    // Where the touch buttons go while no panel is under them. Empty without them.
    [[nodiscard]] Bounds touchButtons(Point size) const;
    // A panel that reaches this far east leaves a strip below it for a row of touch
    // buttons and the attribution.
    [[nodiscard]] bool underTouchButtons(Point size, double east) const;
    [[nodiscard]] double touchRowHeight(Point size) const { return buttonSide(size) + 34; }
    // Top of the lower controls.
    [[nodiscard]] double chartBottom(Point size) const;
    [[nodiscard]] std::vector<widgets::TouchControls::Tile> touchMenu(const UiFrame& frame) const;
    void drawTouch(const UiFrame& frame, std::string editor);
    void resetInspection();
    bool vesselInput(const SDL_Event&, Point);
    void drawVessel(const UiFrame&);
    bool inspectFix_{};
    bool consumedTap_{};
    navigation::DisplayRequests applied_{};
    double lookAheadSeconds_{30};
    navigation::Clock::time_point lastTick_{};
    navigation::Clock::time_point lastInfo_{};
    std::optional<UtcTime> nightDrawn_;
    std::optional<std::tuple<Point, View, ChartPalette, std::uint64_t, unsigned, Bounds, double>> vesselLayout_;
    widgets::OverlayBlock vesselOverlays_{std::numeric_limits<OverlayId>::max() - 6000};
    void indicators(const UiFrame&, const chart_api::chart::StackSummary&);
    navigation::ZoomLevel zoom_{};
    // The last known center chart. It stands in while a camera move awaits the next stack.
    struct ScaleReference {
        std::string id;
        double native{};
        bool approximate{};
    } scaleReference_;
    std::optional<std::tuple<Point, ChartPalette, std::string, std::string, unsigned, double, double, Bounds>> indicators_;
    // Where the warning about the missing S-101 portrayal goes, if at all.
    [[nodiscard]] Bounds portrayalNotice(Point size) const;
    bool basicPortrayal_{}; // Of the charts in view.
    widgets::OverlayBlock indicatorOverlays_{std::numeric_limits<OverlayId>::max() - 5000};
    void updateAttribution(bool visible, const UiFrame& frame, bool community, unsigned depth);

    chart_api::chart::Presentation& renderer_;
    SelectionInspector& inspector_;
    ViewerLayers& layers_;
    const LayerMenuOptions options_;
    TouchCrosshair crosshair_;
    LayerMenu layerMenu_;
    PackManager packs_;
    widgets::OverlayBlock hint_{1ULL << 45};
    std::optional<Bounds> hintArea_;
    bool dismissed_{};
    ChartPiano piano_;
    MeasureTool measure_;
    ManOverboard mob_;
    bool mobFramed_{}, mobShown_{}; // The view follows the boat and the mark, and has yet to start.
    widgets::TouchControls touch_;
    const TouchMode touchMode_;
    bool touchscreen_{};
    double buttonScale_{1};
    StatusBar statusBar_;
    bool traceStatus_{};
    std::string lastStatus_;
    bool searchMoved_{}; // The list or the card takes other room than before.
    std::optional<std::tuple<Point, double, bool, unsigned, ChartPalette>> attributionLayout_;
};

} // namespace chart::app
