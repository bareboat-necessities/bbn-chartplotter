#pragma once
#include <bbn/chart/presentation.hpp>


#include <bbn/chart/coordinates.hpp>

#include <bbn/chart/storage.hpp>
#include <memory>
#include <optional>

union SDL_Event;

namespace chart {

enum class ChartPalette;
namespace app {

// A modal panel owns input, never the chart worker or the render thread.
class PackManager {
public:
    using Process = std::function<bbn::chart::Result<bbn::chart::PackReport>(
        const bbn::chart::PackRequest&, std::stop_token, std::ostream&)>;
    PackManager(bool offline, Process process, std::string_view agreement);
    ~PackManager();
    bool open() const;
    void show();
    void showViewport();
    // Leaves out hints for a mouse.
    void setTouch(bool touch);
    bool handle(const SDL_Event& event, Point size);
    void draw(bbn::chart::ScreenCanvas& renderer, Point size, ChartPalette palette, const View& view,
              std::optional<GeoPoint> boat);

private:
    struct Panel;
    std::unique_ptr<Panel> panel_;
};
}
}
