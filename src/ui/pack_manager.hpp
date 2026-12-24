#pragma once

#include "core/coordinates.hpp"

#include <memory>
#include <optional>

union SDL_Event;

namespace chart {
class Renderer;
enum class ChartPalette;
namespace app {

// A modal panel owns input, never the chart worker or the render thread.
class PackManager {
public:
    explicit PackManager(bool offline);
    ~PackManager();
    bool open() const;
    void show();
    // Leaves out hints for a mouse.
    void setTouch(bool touch);
    bool handle(const SDL_Event& event, Point size);
    void draw(Renderer& renderer, Point size, ChartPalette palette, const View& view,
              std::optional<GeoPoint> boat);

private:
    struct Panel;
    std::unique_ptr<Panel> panel_;
};
}
}
