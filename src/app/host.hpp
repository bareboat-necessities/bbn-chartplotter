#pragma once
#include <bbn/chart/adapters/session.hpp>
namespace chart::app {
using bbn::chart::sdl::OverlayDemo;
void showOverlayDemo(const OverlayDemo&);
void show(bbn::chart::sdl::SessionPlan,navigation::NavigationState* feed=nullptr,
          const std::filesystem::path& routePreview={});
}
