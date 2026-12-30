#pragma once
#include "options.hpp"
#include "overlay_geometry.hpp"
#include <span>
namespace chart_api::chart {
inline constexpr double graticuleBand = 10;
struct VisibilityReport {
    unsigned visibleLayers{};
    bool chartText{}, lightFigures{};
    std::size_t scaleTiles{};
    std::size_t layerTiles{};
    std::size_t annotationCandidates{};
    std::size_t scaleAnnotations{};
    std::size_t semanticAnnotations{};
    std::size_t renderedAnnotations{};
    std::size_t mandatoryAnnotations{};
    std::size_t compactedHazards{};
    std::size_t compactedShorelinePoints{};
    std::size_t limitedAnnotations{};
    std::size_t soundingDensityRejected{};
    double annotationLayoutMilliseconds{};
    std::size_t coveredAnnotations{};
    std::size_t collidingAnnotations{};
    std::size_t dateFeatures{};
    std::size_t categoryFeatures{};
    std::size_t resourceLimitedTiles{};
    std::size_t resourceLimitedRelief{};
    std::size_t visibleDraftRelief{};
    std::size_t submittedTerrainTriangles{};
    bool terrainTransitionPending{}; // Request another frame for terrain morphs or updated overlay reservations.
    bool terrainAwaitingHierarchy{}; // Coarse terrain is shown while staged descendants are being decoded.
    std::size_t visibleOverlays{};
    std::size_t resourceLimitedOverlays{};
    std::size_t rejectedOverlayUpdates{};
    // Screen UI is composited last and tracked separately from map overlays.
    std::uint64_t uiGeneration{};
    std::size_t uiElements{};
    std::size_t resourceLimitedUi{};
    std::size_t rejectedUiUpdates{};
    std::size_t resourceLimitedRasterPages{};
    std::size_t retainedRasterDraws{};
    std::size_t visibleBasemapPages{};
    std::size_t resourceLimitedBasemapPages{};
    std::size_t basemapGpuBytes{};
    bool graticule{}, graticuleFrame{};
};

// Non-geographic UI planes draw after all map layers. Their owners keep a
// separate ID space and may withdraw controls rejected by the device.
class ScreenCanvas {
public:
    virtual OverlayBatchResult applyUiBatch(OverlayBatch) = 0;

protected:
    ~ScreenCanvas() = default;
};
class Presentation : public ScreenCanvas {
public:
    virtual std::span<const OverlayId> unavailableUi() const = 0;
    virtual OverlayBatchResult applyOverlayBatch(OverlayBatch) = 0;
    virtual void displayLayers(unsigned mask, bool nautical, Units, Density, float symbols, float soundings) = 0;
    virtual void grid(std::optional<Palette>, double bottomInset, bool framed) = 0;
    virtual void setNightShadow(std::optional<GeoPoint> sun) = 0;

protected:
    ~Presentation() = default;
};
} // namespace chart_api::chart
