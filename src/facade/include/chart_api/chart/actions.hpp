#pragma once
#include "common.hpp"
#include "view.hpp"
#include <filesystem>
#include <vector>

namespace chart_api::chart {
namespace detail {
struct Scene;
}
enum class ActionId {
    zoomIn,
    zoomOut,
    goHome,
    previousView,
    nextView,
    northUp,
    toggleRelief,
    refresh,
    cancelTransition,
    resetView,
    centerOn,
    setScale,
    setRotation,
    setTilt,
    panByPixels,
    fitBounds,
    fitChart,
    openChart,
    snapshot,
    zoomAt,
    openCell,
    fitWeather,
    count
};
struct ZoomAnchor {
    Pixel pixel;
    double factor;
};
enum class Parameter { none, position, denominator, degrees, pixels, bounds, chartId, path, zoomAnchor, cell };
using Argument =
    std::variant<std::monostate, GeoPosition, double, Point, GeoBounds, std::string, std::filesystem::path, ZoomAnchor>;
struct ActionState {
    ActionId id;
    std::string localizationKey;
    bool enabled{}, checked{}, available{}, busy{};
    std::string disabledReason;
    Parameter parameter{};
};
struct ViewChanged {
    View view;
};
struct ViewSettled {
    View view;
};
class Actions {
public:
    View view() const;
    Point viewport() const;
    void setViewport(Point size);
    void setReliefEnabled(bool);
    void setReliefStyle(ReliefStyle);
    void fit(Bounds projected, Point size, double fraction = 0.88, double rotation = 0, double tilt = 0);
    void restore(View, Point size);
    void panByPixels(Pixel);
    void transform(double scaleRatio, Pixel from, Pixel to, double rotationDelta = 0, double tiltDelta = 0);
    void orient(double rotationDelta, double tiltDelta, Pixel anchor);
    void zoomAt(Pixel anchor, double magnification);
    void zoomIn();
    void zoomOut();
    Result<void> centerOn(GeoPosition);
    Result<void> panByDegrees(double latitude, double longitude);
    Result<void> zoomAtPosition(GeoPosition, double magnification);
    Result<void> openCell(std::string id);
    Result<void> setScale(double denominator);
    Result<void> fitBounds(GeoBounds);
    // Fit the committed forecast, including coverage across the date line.
    Result<void> fitWeather();
    Result<void> fitChart(const std::string&);
    void setRotation(double degrees);
    void rotateBy(double degrees);
    void setTilt(double degrees);
    void rememberHome();
    void goHome();
    void resetView();
    bool previousView();
    bool nextView();
    Result<void> transitionTo(GeoPosition, std::chrono::milliseconds duration);
    void cancelTransition();
    Result<void> openChart(std::filesystem::path);
    Result<void> reloadVisibleCharts();
    ActionState state(ActionId) const;
    std::vector<ActionState> registry() const;
    Result<void> execute(ActionId, const Argument& = {});

private:
    friend struct detail::Scene;
    explicit Actions(detail::Scene& s) : scene(s) {}
    detail::Scene& scene;
};
} // namespace chart_api::chart
