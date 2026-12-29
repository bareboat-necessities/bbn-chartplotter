#pragma once
#include "../engine.hpp"
#include "../magnification.hpp"
#include "../panels.hpp"
#include "../touch_mode.hpp"
#include "window_scale.hpp"
namespace chart_api::chart::sdl {
// Callbacks run synchronously, outside engine locks, on the render thread.
// All snapshots passed by reference are borrowed for that one call.
struct PanelHost {
    std::function<void(Bounds, bool)> setHome;
    std::function<void(bool)> invalidate;
    std::function<std::shared_ptr<const ChartQuilt>()> quilt;
    std::function<bool()> releaseReference;
    std::function<void(std::vector<ChartStackEntry>, const StackSummary&, Point)> setStack;
    std::function<const ChartStackEntry*(Point)> centerChart;
    std::function<bool()> waiting, wantsStatus, menuOpen, presented;
    std::function<std::string_view()> inspection;
    std::function<void(UiFrame, const StackSummary&)> draw;
    std::function<void(const VisibilityReport&, Point)> reportVisibility;
};
struct SessionOptions {
    EngineOptions configuration;
    int width{}, height{}, pickTolerance{};
    bool explicitSize{}, batchMode{}, exactView{}, fixedSnapshot{}, reliefEnabled{}, touchCrosshair{}, profile{};
    bool basemapOnly{}, localInputs{}, importedCm93{}, customCache{}, graticule{}, graticuleFrame{true}, nightShadow{};
    bool noTides{}, noCurrents{}, broad{}, allowOriginal{};
    bool overlayDemo{}; // The host supplies a simulated boat and traffic.
    unsigned hydroDays{};
    ::chart::hydro::Provider hydroProvider{};
    ::chart::app::TouchMode touchMode{};
    ::chart::app::Magnification magnification{};
    std::optional<double> uiScale;
    Bounds home;
    std::optional<View> savedHome;
    double rotation{}, tilt{};
    ReliefStyle reliefStyle;
    ::chart::ChartDisplay display;
    ProviderLayers providers;
};
// Mutable controls belong to the SDL owner thread. Update them before advance().
class MapSession {
public:
    virtual ~MapSession() = default;
    PanelHost panels;
    bool dirty{true}, moved{}, originalRaster{};
    std::optional<SafetyField> safetyInput;
    std::string safetyText, safetyError;
    virtual bool safetyAvailable() const = 0;
    virtual void applySafety(SafetyField, std::string_view metres) = 0;
    virtual void cyclePalette() = 0;
    virtual void showOriginal(bool) = 0;
    virtual void setSymbols(double) = 0;
    virtual void display(const ::chart::ChartDisplay&, ProviderLayers) = 0;
    virtual void providersChanged() = 0;
    virtual void updateActiveCharts(bool centerOnly = false) = 0;
    virtual void inspectVisibility(Point) = 0;
    virtual void resize() = 0;
    virtual bool official() const = 0;
    virtual std::optional<int> waitMilliseconds(bool visible, bool night) = 0;
    virtual void beginFrame() = 0;
    virtual void advance() = 0;
    virtual bool readyForStations() const = 0;
    // Returns true when a finite capture or frame sequence has completed.
    virtual bool present() = 0;
    virtual void close() = 0;
};
struct SessionPlan {
    SessionOptions settings;
    std::function<bool(View, Point)> startsOnRaster;
    // One-shot attachment. Destroy the session and any inspectors before
    // detaching the engine surface. Keep the window alive until detachment.
    std::function<std::unique_ptr<MapSession>(Engine&, SDL_Window*, double, double)> open;
};
SessionPlan plan(const EngineOptions& options);
} // namespace chart_api::chart::sdl
#include "../processing.hpp"
namespace chart_api::chart::sdl {
struct OverlayBenchmark {
    chart_api::chart::EngineOptions config;
    Bounds home;
    bool exactView, reliefEnabled;
    int frames, width, height;
    std::optional<double> magnify, uiScale, rotation, tilt;
    ReliefStyle reliefStyle;
    std::filesystem::path snapshot;
};

// Runs a typed command, invoking the host only for an interactive or snapshot session.
int run(JobRequest, std::function<void(SessionPlan)> display, std::function<void(const OverlayBenchmark&)> benchmark);
} // namespace chart_api::chart::sdl
