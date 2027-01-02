#pragma once
#include <chart_api/chart/presentation.hpp>
#include <chart_api/chart/coordinates.hpp>

#include <chart_api/chart/tools/pack_process.hpp>
#include <functional>
#include <memory>
#include <optional>

union SDL_Event;

namespace chart {

enum class ChartPalette;
namespace app {

// A modal panel owns input, never the chart worker or the render thread.
class PackManager {
public:
    PackManager(bool offline, setup::PackProcess process, std::string_view agreement);
    ~PackManager();
    bool open() const;
    void show();
    void hide();
    void showViewport();
    // Open the installed charts and ask the publisher for newer ones. Offline
    // this is show(). A running job keeps its page here and in showImport().
    void showUpdates();
    // Open the choice of folders to import from.
    void showImport();
    // Follow a change of the engine's network mode. Downloads under way go on.
    void setOffline(bool offline);
    void setAutoRelief(bool enabled);
    // Whether these NOAA terms were accepted before, and how to remember it once they are.
    void setAgreement(bool accepted, std::function<void()> remember);
    // Refresh only when the worker or the activity ring needs it.
    bool tick();
    bool waiting() const;
    bool handle(const SDL_Event& event, Point size);
    void draw(chart_api::chart::ScreenCanvas& renderer, Point size, ChartPalette palette, const View& view,
              std::optional<GeoPoint> boat);

private:
    struct Panel;
    std::unique_ptr<Panel> panel_;
};
}
}

namespace chart_api::chart { using ::chart::app::PackManager; }
