/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once
#include <chart_api/chart/presentation.hpp>


#include <chart_api/chart/drawing.hpp>
#include <chart_api/chart/widgets/overlay_painter.hpp>
#include <chart_api/chart/widgets/pointer.hpp>

#include <limits>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <variant>
#include <vector>

namespace chart {



struct LayerMenuNumber {
    float value{}, minimum{}, maximum{}, step{};
    unsigned precision{};
    std::string suffix;

    bool operator==(const LayerMenuNumber&) const = default;
};

struct LayerMenuEntry {
    std::uint64_t id;
    std::string label;
    bool visible{true};
    bool suppressesCompositesWhenHidden{};
    std::uint64_t exclusiveGroup{};
    std::optional<LayerMenuNumber> number{};
    // An opt-in source that starts disabled is not a hidden-layer warning.
    bool notifyWhenHidden{true};
    // Not chart content, so Show all leaves it alone.
    bool tool{};

    bool operator==(const LayerMenuEntry&) const = default;
};

struct LayerVisibilityChange {
    std::uint64_t id;
    bool visible;
    std::optional<float> number{};

    bool operator==(const LayerVisibilityChange&) const = default;
};

class LayerMenuModel {
public:
    // IDs must be unique. Reordering or replacing entries preserves edits to surviving IDs.
    bool setEntries(std::span<const LayerMenuEntry> entries);
    void open();
    void cancel();
    [[nodiscard]] bool isOpen() const { return open_; }
    [[nodiscard]] std::span<const LayerMenuEntry> entries() const { return entries_; }
    [[nodiscard]] bool visible(std::size_t index) const;
    [[nodiscard]] std::optional<float> number(std::size_t index) const;
    void toggle(std::size_t index);
    bool adjust(std::size_t index, int steps);
    void showAll();
    [[nodiscard]] std::vector<LayerVisibilityChange> apply();

private:
    void stage(const LayerMenuEntry& entry, bool visible);

    std::vector<LayerMenuEntry> entries_;
    std::map<std::uint64_t, std::variant<bool, float>> edits_;
    bool open_{};
};

class LayerMenu {
public:
    [[nodiscard]] bool open() const { return model_.isOpen(); }
    bool takePackRequest() { return std::exchange(packRequest_, false); }
    void setEntries(std::span<const LayerMenuEntry> entries);
    void setViewport(Point size, double bottomInset = 0);
    // Taller rows and buttons for fingers. The hint then omits the keyboard shortcut.
    void setTouch(bool touch);
    // Height of those rows, relative to the size of their text.
    void setButtonScale(double scale);
    bool handle(const SDL_Event& event);
    [[nodiscard]] std::vector<LayerVisibilityChange> takeChanges();
    void draw(chart_api::chart::Presentation& renderer, bool showStatus);
    void presented(chart_api::chart::Presentation& renderer);

private:
    struct Target {
        std::size_t control;
        int adjustment{};

        bool operator==(const Target&) const = default;
    };

    struct Press {
        Point start;
        std::optional<widgets::Finger> finger;
        std::optional<Target> target;
    };

    void close();
    void changeControls();
    void select(std::size_t control);
    void turnPage(int direction);
    void activate(Target target);
    [[nodiscard]] std::optional<Target> hit(Point position) const;
    bool pointer(const SDL_Event& event);

    Point size_{1280, 800};
    double windowHeight_{800};
    bool touch_{};
    double buttonScale_{1};
    LayerMenuModel model_;
    std::vector<LayerVisibilityChange> changes_;
    std::size_t focus_{};
    std::size_t page_{};
    std::optional<Press> press_;
    widgets::OverlayBlock overlays_{std::numeric_limits<OverlayId>::max() - 2000};
    bool hidden_{};
    bool packRequest_{};
    bool statusVisible_{};
    bool redraw_{true};
    bool ready_{};
};

} // namespace chart
