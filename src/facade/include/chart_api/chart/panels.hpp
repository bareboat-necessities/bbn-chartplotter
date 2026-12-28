#pragma once
#include "palette.hpp"
#include "chart_stack.hpp"
#include "status_content.hpp"
namespace chart::app {
struct ProviderLayers {
    ChartProviderSelection charts{0};
    bool noaaTiles{};

    bool operator==(const ProviderLayers&) const = default;
};

enum class SafetyField { contour, depth };
// Settings the touch menu shows that the viewer owns.
struct TouchMenuState {
    bool safety{}; // The safety thresholds can be edited.
    double safetyContour{}, safetyDepth{};
    std::optional<bool> originalRaster{}; // Empty without raster charts.
    bool fullscreen{};
};

struct UiFrame {
    Point logical;
    View view{};
    ChartPalette palette;
    bool batchMode{};
    bool worldOverview{};
    bool official{};
    bool osmBasemap{};
    StatusContent status{};
    TouchMenuState touch{};
    bool coveragePending{}; // The current camera has no final coverage result yet.
};

}
namespace chart_api::chart {
using ::chart::app::ProviderLayers;
using ::chart::app::SafetyField;
using ::chart::app::UiFrame;
using ::chart::app::StatusContent;
}
