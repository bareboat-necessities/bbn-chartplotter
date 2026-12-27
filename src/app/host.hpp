#pragma once
#include <bbn/chart/adapters/session.hpp>
namespace chart::app {
using bbn::chart::sdl::OverlayDemo;
void showOverlayDemo(const OverlayDemo &);
namespace setup {
struct Profile;
}
bool show(bbn::chart::sdl::SessionPlan, navigation::NavigationState *feed = nullptr,
          const setup::Profile *profile = nullptr, const std::filesystem::path &routePreview = {});
} // namespace chart::app
