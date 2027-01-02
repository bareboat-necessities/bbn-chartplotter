/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "core/raster.hpp"
#include "facade/radar_state.hpp"
#include "facade/include/chart_api/chart/presentation.hpp"
#include "render/graticule_scene.hpp"
#include "render/overlays.hpp"
#include "facade/include/chart_api/chart/activity.hpp"

#include <memory>
#include <optional>
#include <span>
#include <vector>

struct SDL_Window;
namespace chart_api::chart::vulkan {struct Composition;}

namespace chart {

struct HeightTile;
struct TerrainTileId;
struct BasemapRenderSet;
enum class ChartPalette;
class ResourceManager;
class DatasetGeneration;

enum class VisibilityCause {
    scale, sourceScamin, scaleMinimum, portrayalScale, compilationScale, semanticScale,
    displayMode, worldView, reliefView, layer, coverage, collision, soundingDensity, hiddenParent, annotationBudget
};

struct VisibilityFinding {
    std::string cell;
    VisibilityCause cause;
    LayoutKind kind{};
    double scaleLimit{};
};

using chart_api::chart::VisibilityReport;

struct RendererOptions {
    // Zero chooses the default sample count when creating the swapchain.
    unsigned samples{};
    unsigned cacheMiB{128};
    // Present the newest finished frame at each refresh when the surface
    // supports it, instead of queueing frames in order.
    bool mailbox{};
    bool profile{};
    std::shared_ptr<ResourceManager> resources{};
};

using chart_api::chart::GeometryActivity;

struct RenderResourceCounts {
    std::size_t textures{};
    std::size_t textureDescriptorSets{};
    std::size_t terrainTextures{};
    std::size_t previousTerrainTextures{};
    std::size_t retiredTextures{};
};

struct SoundingPick {
    GeoPoint position;
    std::optional<double> encodedDepth;
    bool operator==(const SoundingPick&) const = default;
};

struct ChartFeaturePick {
    std::shared_ptr<const DatasetGeneration> generation;
    std::size_t ordinal{};
    std::optional<SoundingPick> sounding;
    double distancePixels{};
    GeoPoint position; // Plotted anchor where present, otherwise the chart-plane pick.
    bool symbol{};     // Whether the anchor is present.
};

struct PresentedPick {
    std::optional<GeoPoint> chartPlane;
    std::vector<OverlayHit> overlays;
    std::vector<ChartFeaturePick> chartFeatures;
    bool truncated{};
    bool rasterCoversChart{};
    // The painted raster chart at this point, where vector coverage did not cover it.
    std::shared_ptr<const Chart> rasterChart;
};

class Renderer : public chart_api::chart::Presentation {
public:
    explicit Renderer(SDL_Window* window, RendererOptions options = {});
    ~Renderer();

    Renderer(const Renderer&) = delete;
    Renderer& operator=(const Renderer&) = delete;

    // The window outlives the renderer. Register immutable charts on the render
    // thread and unregister them before modifying or destroying them.
    // Registering keeps a chart available; it does not draw it.
    void addChart(const Chart& chart);
    // Keep displayed geometry alive for picking until another frame is presented.
    void addChart(std::shared_ptr<const Chart> chart);
    void removeChart(const Chart& chart);
    // Draw exactly these registered charts, bottom first: the active plan.
    // Registered charts left out stay available for a later plan.
    void setActiveCharts(std::span<const Chart* const> charts);
    void setBasemap(const BasemapRenderSet& basemap);
    void setBasemapPalette(ChartPalette palette);
    // Change visible overlays and sounding numerals without replacing charts.
    void setChartDisplay(ChartDisplay display);
    void displayLayers(unsigned mask,bool nautical,chart_api::chart::Units units,chart_api::chart::Density density,
                       float symbols,float soundings) override {
        setChartDisplay({mask,static_cast<SoundingUnit>(units),{static_cast<DeclutterMode>(density),symbols,soundings},nautical});
    }
    void grid(std::optional<chart_api::chart::Palette> palette,double inset,bool framed) override {
        setGraticule(palette ? std::optional{GraticuleStyle{static_cast<ChartPalette>(*palette),inset,framed}} : std::nullopt);
    }
    void setAnnotationLayers(bool chartText, bool lightFigures);
    // Size of chart symbols, soundings and text, relative to the logical pixels
    // that everything else is drawn in. Lines, patterns and light rings keep theirs.
    void setSymbolScale(double scale);
    // Select the already prepared original BSB page on the next draw.
    void showOriginalRaster(bool original);
    // Submit a terrain hierarchy from coarse to fine. An uploaded ancestor
    // covers each quadrant until its replacement can be drawn.
    void setTerrainTiles(std::vector<std::shared_ptr<const HeightTile>> tiles,
                         std::optional<bool> hierarchyPending = {});
    // Show charts with this atlas's symbols, palette and background. The first
    // chart with an atlas sets one if none is set. Chart vertices hold palette
    // tokens, so this changes the palette without re-uploading chart geometry.
    // The atlas must have the layout the charts were prepared with.
    bool setAtlas(const SymbolAtlas& atlas);
    void resetAtlas();
    // Copy the north-up RGBA image and present it over the native charts.
    void setRaster(const Raster& raster);
    void clearRaster();
    // Submit a batch on the render thread. An upsert replaces the object
    // with the same ID. Pending frames keep their own GPU resources.
    OverlayBatchResult applyOverlayBatch(OverlayBatch batch) override;
    // Independent screen layer. IDs are local to this layer. Only fixed,
    // non-pickable screen paths and annotations belong here.
    OverlayBatchResult applyUiBatch(OverlayBatch batch) override;
    // Coordinate lines, labels and the scale frame, in a layer between the chart
    // and its dynamic overlays. An empty style hides them.
    void setGraticule(std::optional<GraticuleStyle> style);
    // Darken the side of the world turned away from the sun, which stands
    // overhead at this position. Only world views show it. See
    // nightShadowStrength(). Without a position there is no shadow.
    void setNightShadow(std::optional<GeoPoint> sun) override;
    // Return visible hits from top to bottom, in the last drawn logical view.
    [[nodiscard]] std::vector<OverlayHit> pickOverlays(Point logicalPixels, double tolerance = 4) const;
    // Uses the last successfully presented view, including layout, scale, exact
    // coverage and the geometry that actually acquired a GPU buffer.
    [[nodiscard]] PresentedPick pick(Point pixel, double logicalTolerance = 4,
                                     PixelSpace space = PixelSpace::logical) const;
    [[nodiscard]] GeometryActivity geometryActivity() const;
    // Collect on demand on the render thread, including textures awaiting a fence.
    [[nodiscard]] RenderResourceCounts resourceCounts() const;
    // CPU/GPU admission failures in the last successfully presented frame.
    [[nodiscard]] std::span<const OverlayId> unavailableOverlays() const;
    // UI owners use these IDs to suspend controls whose artwork is unavailable.
    [[nodiscard]] std::span<const OverlayId> unavailableUi() const override;
    // Inspect suppressed annotations within a few logical pixels of the probe.
    void inspectVisibility(Point pixel);
    [[nodiscard]] VisibilityReport visibilityReport() const;
    // The height payload contributed inside its distance band in the last
    // presented frame. Include transitions to count fractional contribution.
    // Call on the render thread.
    [[nodiscard]] bool presentedTerrainTile(TerrainTileId id, const HeightTile* source,
                                            bool includeTransition = false) const;
    [[nodiscard]] std::span<const VisibilityFinding> visibilityFindings() const;
    // Reclaim completed staging and check for more room after a relief upload was denied.
    [[nodiscard]] bool reliefUploadMayRetry();
    [[nodiscard]] bool terrainHierarchyMayAdvance() const;
    // Returns true when a visible dirty drawable was refreshed.
    [[nodiscard]] bool prepareDrawable();
    // Retry denied visible chart geometry after its blocking draft frame completes or GPU headroom grows.
    [[nodiscard]] bool chartGeometryUploadPending() const;
    [[nodiscard]] bool chartGeometryUploadMayRetry();
    // Poll completed upload fences and check for room to retry a denied chart raster upload.
    [[nodiscard]] bool chartRasterUploadMayRetry();
    [[nodiscard]] bool basemapUploadMayRetry();
    [[nodiscard]] bool basemapViewReady() const;
    [[nodiscard]] std::span<const Chart* const> supersededBasemapPages() const;
    [[nodiscard]] std::span<const Chart* const> presentedBasemapPages() const;
    // Capture the next successfully presented frame on the render thread.
    void requestSnapshot();
    [[nodiscard]] std::optional<Raster> takeSnapshot();
    bool draw(View view, std::span<chart_api::chart::detail::RadarImage> radar = {});
    void resize();
    void setComposition(const chart_api::chart::vulkan::Composition&);
    void setViewport(std::optional<chart_api::chart::Viewport> viewport);
    [[nodiscard]] std::string deviceName() const;

private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace chart
