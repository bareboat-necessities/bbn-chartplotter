#pragma once
#include <chart_api/chart/widgets/overlay_painter.hpp>
#include <chart_api/chart/widgets/pointer.hpp>
#include <chart_api/chart/engine.hpp>
#include <chart_api/chart/panels.hpp>
#include <functional>

namespace chart::app {
class WeatherPanel {
    using Api = chart_api::chart::Engine;
    struct Button {
        Bounds box;
        std::function<void(double)> action;
        bool slider{};
    };
    widgets::OverlayBlock block{(1ULL << 61)};
    std::vector<Button> buttons;
    std::optional<widgets::PointerOwner> owner;
    std::optional<Button> active;
    std::filesystem::path directory;
    std::vector<std::filesystem::path> files;
    std::string entry, error;
    int page{}, context{};
    bool expanded{}, browse{}, typing{};
    Point cursor{};
    Bounds panel{};
    void list(std::filesystem::path);
    void open(const std::filesystem::path&);
    void edit(bool);

  public:
    Api* engine{};
    void cancelPathEntry() {
        if (typing)
            edit(false);
    }
    bool handle(const SDL_Event&, Point);
    void draw(chart_api::chart::Presentation&, const UiFrame&, Bounds, std::optional<GeoPoint>, bool);
};
} // namespace chart::app
