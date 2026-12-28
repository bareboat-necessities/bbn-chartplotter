#pragma once
#include "actions.hpp"
#include "layers.hpp"
#include "target.hpp"
#include "activity.hpp"
#include "presentation.hpp"
namespace chart_api::chart {
struct Image {
    unsigned width, height;
    std::vector<std::uint8_t> rgba;
};
struct ResourceUsage {
    std::size_t cpuBytes{},gpuBytes{},peakCpuBytes{},peakGpuBytes{};
};
struct FrameStatistics {
    std::uint64_t presented{};
    double lastFrameMilliseconds{};
    std::string device;
    GeometryActivity activity;
    std::size_t limitedOverlays{};
    std::optional<View> lastPresented;
};
struct FramePresented {
    std::uint64_t index;
    View view;
};
struct RedrawRequested {};
struct RenderingLimited {
    std::string message;
};
struct DeviceLost {};
struct SurfaceSize {
    Point logical, framebuffer;
};
class Rendering {
public:
    Result<void> attach(RenderTarget);
    void detach();
    Presentation* presentation() const noexcept;
    Result<void> resize(SurfaceSize);
    Result<void> setViewport(Viewport);
    Result<void> update();
    bool needsFrame() const;
    void requestFrame();
    Result<bool> renderFrame();
    Result<Image> capture();
    Result<void> snapshot(const std::filesystem::path&);
    FrameStatistics statistics() const;
#ifndef CHART_API_CHART_CAMERA_ONLY
    ResourceUsage memory() const;
#endif
    std::optional<std::chrono::steady_clock::time_point> nextDeadline() const;
    GeoBounds visibleBounds() const;
    double metersPerPixel() const;
    GeoPosition screenToGeo(Pixel, PixelSpace space = PixelSpace::logical) const;
    Pixel geoToScreen(GeoPosition, PixelSpace space = PixelSpace::logical) const;

private:
    friend class Inspector;
    friend struct detail::Scene;
    explicit Rendering(detail::Scene& s) : scene(s) {}
    detail::Scene& scene;
    Result<bool> draw(Image*);
};
} // namespace chart_api::chart
