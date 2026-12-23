/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#ifdef BBN_HAS_FEATURE_DATABASE
#include "navigation/contexts.hpp"
#endif
#include "navigation/orientation.hpp"
#include "hydro/worker.hpp"
#include "navigation/indicators.hpp"
#include "ui/chart_piano.hpp"
#include "ui/measure_tool.hpp"
#include "ui/pack_manager.hpp"
#include "ui/selection_inspector.hpp"
#include "ui/status_bar.hpp"
#include "ui/touch_crosshair.hpp"
#include "ui/viewer_interaction.hpp"
#include "ui/viewer_layers.hpp"

#include <optional>
#include <tuple>

namespace chart::app {

struct UiFrame {
    Point logical;
    View view{};
    ChartPalette palette;
    bool batchMode{};
    bool worldOverview{};
    bool official{};
    bool osmBasemap{};
    StatusContent status{};
};

// Main-thread controls share one screen-space layer. Only the piano's geographic
// coverage preview and the selected feature highlight belong to the map.
class ViewerUi {
public:
    ViewerUi(Renderer& renderer, SelectionInspector& inspector, bool touchCrosshair,
             ViewerLayers& layers, LayerMenuOptions options);

    // The viewer supplies the active chart stack and consumes the resulting quilt.
    [[nodiscard]] ChartPiano& piano() { return piano_; }
    [[nodiscard]] const MeasureTool& measure() const { return measure_; }
    [[nodiscard]] bool wantsStatus() const { return statusBar_.enabled() || traceStatus_; }
    [[nodiscard]] double statusHeight() const { return statusBar_.height(); }
    [[nodiscard]] bool menuOpen() const { return layerMenu_.open() || packs_.open(); }
    [[nodiscard]] bool waiting() const { return crosshair_.waiting(); }
    [[nodiscard]] std::string_view inspection() const {
        // The center cursor already has its own two-line inspection toolbar.
        return crosshair_.enabled() ? std::string_view{} : std::string_view{inspector_.label()};
    }

#ifdef BBN_HAS_FEATURE_DATABASE
    std::unique_ptr<navigation::Contexts> contexts;
    Uint32 geoEvent{};
    bool geoPainted{};
    navigation::Context tab{};
    void drawGeography(const UiFrame&);
    bool geoInput(const SDL_Event&, Point);
#endif
    std::unique_ptr<hydro::Worker> water;
    Uint32 waterEvent{};
    void drawHydro(const UiFrame&);
    bool hydroInput(const SDL_Event&, Point);
    struct Marker { Point point; std::string id; int bin; hydro::Product product; bool eventsOnly{}; };
    std::vector<Marker> markers;
    std::optional<Marker> selectedStation;
    int timeMinutes{}, hoursShown{24};
    bool hydroPainted{};
    bool stationLocal{};
    navigation::Snapshot vessel{};
    navigation::Fix fix{};
    navigation::Orientation orientation{};
    bool following() const { return layers_.follow; }
    void suspendFollow();
    bool tick(Interaction&, const navigation::NavigationState*, bool& moved);
    enum class Action { none, redraw, providersChanged, quiltChanged };
    [[nodiscard]] Action handle(const SDL_Event& event, Point size, Interaction& interaction);
    void handlePick(Interaction::Action action, Point position);
    [[nodiscard]] bool updateInspection();
    void invalidate(bool moved);
    void draw(UiFrame frame, const ActivePlan& plan);
    [[nodiscard]] bool presented();
    void reportVisibility(const VisibilityReport& report, Point center) const;

private:
    Action applyLayers(Interaction& interaction);
    bool measureInput(const SDL_Event& event, Interaction& interaction);
    void drawMeasure(const UiFrame& frame);
    void resetInspection();
    bool vesselInput(const SDL_Event&, Point);
    void drawVessel(const UiFrame&);
    bool inspectFix_{};
    bool consumedTap_{};
    navigation::DisplayRequests applied_{};
    double lookAheadSeconds_{30};
    navigation::Clock::time_point lastTick_{};
    navigation::Clock::time_point lastInfo_{};
    std::optional<std::tuple<Point, View, ChartPalette, std::uint64_t, unsigned, Bounds, double>> vesselLayout_;
    void indicators(const UiFrame&, const ActivePlan&);
    navigation::ZoomLevel zoom_{};
    std::string reference_;
    std::optional<std::tuple<Point, ChartPalette, std::string, std::string, unsigned, double>> indicators_;
    void updateAttribution(bool visible, const UiFrame& frame, bool community, unsigned depth);

    Renderer& renderer_;
    SelectionInspector& inspector_;
    ViewerLayers& layers_;
    const LayerMenuOptions options_;
    TouchCrosshair crosshair_;
    LayerMenu layerMenu_;
    PackManager packs_;
    ChartPiano piano_;
    MeasureTool measure_;
    StatusBar statusBar_;
    bool traceStatus_{};
    std::string lastStatus_;
    std::optional<std::tuple<Point, double, bool, unsigned, ChartPalette>> attributionLayout_;
};

} // namespace chart::app
