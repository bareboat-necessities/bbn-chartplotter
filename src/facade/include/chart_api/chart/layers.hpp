#pragma once
#include "chart_stack.hpp"
#include "options.hpp"
#include "view.hpp"
#include <string_view>
namespace chart_api::chart {
namespace detail {
struct Scene;
}
enum class Layer {
    coverage,
    depthAreas,
    depthContours,
    navigationAids,
    soundings,
    shorelines,
    basemapWater,
    basemapLand,
    inlandWater,
    basemapCoastline,
    terrain,
    nauticalCharts,
    basemap,
    graticule,
    nightShadow,
    rasterCharts,
    chartText,
    lights,
    underwaterRelief,
    tides,
    currents,
    ownship,
    rangeRings,
    userOverlays,
    weather,
    graticuleFrame,
    count
};
enum class VisibilityReason {
    visible,
    disabled,
    parentDisabled,
    outsideScale,
    noCoverage,
    noData,
    loading,
    preparationPending,
    unsupported,
    resourceLimited,
    failed
};
struct LayerStatus {
    bool requested, effective;
    VisibilityReason reason;
};
struct ChartEntry {
    std::string id, name, sharedCell;
    Provider provider{};
    unsigned nativeScale{};
    double displayScale{};
    Bounds coverage;
    bool available{}, loading{}, active{}, hidden{}, replaced{}, overzoom{};
    std::string edition{}, update{}, issueDate{};
    std::optional<unsigned> expectedUpdate{};
    std::optional<double> effectiveSafetyContourMeters{};
    bool s101{}, raster{};
    std::string rasterDepthUnits{};
    // Resident vector portrayal only. Never a statement about safe water.
    std::optional<bool> hasContourOrSoundingGeometry{};
};
// What quilt(), isolate() and hideChart() left in force.
struct ChartSelection {
    std::string reference; // The chart on top. It ends by itself once the center leaves that chart.
    bool isolated{};       // No other chart is drawn.
    std::vector<std::string> hidden, editions; // Editions that were preferred over the one that replaces them.
    bool automatic() const { return reference.empty() && hidden.empty() && editions.empty(); }
};
struct ProviderInfo {
    Provider provider;
    std::string name;
    bool enabled;
    bool supported{true};
    std::string id{}, product{}, producer{}, terms{};
};
struct ChartLoading {};
struct ChartReady {
    std::string chartId;
};
struct ChartFailed {
    std::string chartId, reason;
};
struct OverzoomChanged {
    bool overzoom;
};
struct CoverageChanged {
    bool covered;
};
struct DepthAvailabilityChanged {
    bool visible;
};
struct PortrayalChanged {
    Palette palette;
};
struct ChartStackChanged {};
struct ActiveChartsChanged {};
struct ChartSelected {
    std::string chartId;
};
struct LayerChanged {
    Layer layer;
    bool visible;
};
class Layers {
public:
    LayerStatus status(Layer) const;
    Result<void> show(Layer);
    Result<void> hide(Layer);
    Result<void> toggle(Layer);
    Result<void> enableProvider(Provider, bool enabled = true);
    std::vector<ProviderInfo> providers() const;
    std::vector<ChartEntry> chartStack() const;
    // The charts of the current view in paint order, bottom first, and those it
    // still waits for. chartStack() covers only the center of the view.
    StackSummary painted() const;
    Result<void> quilt(const std::string&);
    Result<void> isolate(const std::string&);
    Result<void> hideChart(const std::string&);
    // Ends hideChart() for this chart, wherever it is, and changes nothing else.
    Result<void> showChart(const std::string&);
    void restoreAutomaticSelection();
    ChartSelection selection() const;

private:
    friend struct detail::Scene;
    explicit Layers(detail::Scene& s) : scene(s) {}
    detail::Scene& scene;
    Result<void> change(Layer, bool);
    Result<void> choose(const std::string&, bool, bool);
};
} // namespace chart_api::chart
