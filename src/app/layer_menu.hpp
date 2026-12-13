/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "render/overlays.hpp"

#include <map>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

union SDL_Event;

namespace chart {

class Renderer;

struct LayerMenuEntry {
    std::uint64_t id;
    std::string label;
    bool visible{true};
    bool suppressesCompositesWhenHidden{};

    bool operator==(const LayerMenuEntry&) const = default;
};

struct LayerVisibilityChange {
    std::uint64_t id;
    bool visible;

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
    void toggle(std::size_t index);
    void showAll();
    [[nodiscard]] std::vector<LayerVisibilityChange> apply();

private:
    void stage(const LayerMenuEntry& entry, bool visible);

    std::vector<LayerMenuEntry> entries_;
    std::map<std::uint64_t, bool> edits_;
    bool open_{};
};

class LayerMenu {
public:
    [[nodiscard]] bool open() const { return model_.isOpen(); }
    void setEntries(std::span<const LayerMenuEntry> entries);
    void setViewport(Point size);
    bool handle(const SDL_Event& event);
    [[nodiscard]] std::vector<LayerVisibilityChange> takeChanges();
    void draw(Renderer& renderer, bool showStatus);
    void presented(Renderer& renderer);

private:
    using Finger = std::pair<std::int64_t, std::int64_t>;

    struct Press {
        Point start;
        std::optional<Finger> finger;
        std::optional<std::size_t> control;
    };

    void close();
    void changeControls();
    void select(std::size_t control);
    void turnPage(int direction);
    void activate(std::size_t control);
    [[nodiscard]] std::optional<std::size_t> hit(Point position) const;
    bool pointer(const SDL_Event& event);

    Point size_{1280, 800};
    LayerMenuModel model_;
    std::vector<LayerVisibilityChange> changes_;
    std::size_t focus_{};
    std::size_t page_{};
    std::optional<Press> press_;
    std::vector<OverlayId> overlays_;
    bool hidden_{};
    bool statusVisible_{};
    bool redraw_{true};
    bool ready_{};
};

} // namespace chart
