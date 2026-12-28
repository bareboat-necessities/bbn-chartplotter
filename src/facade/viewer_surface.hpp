#pragma once
#include "chart_runtime.hpp"
#include <chart_api/chart/engine.hpp>
namespace chart::app {
// The native inspector and screen widgets still need this reference until their
// picking and overlay operations move to public domains. Engine owns the device.
struct ChartRuntime;
Renderer& attachViewerSurface(chart_api::chart::Engine&, SDL_Window*, const RendererOptions&,
                              std::unique_ptr<ChartRuntime> runtime = {});
} // namespace chart::app
