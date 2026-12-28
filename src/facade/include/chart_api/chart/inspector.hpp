#pragma once
#include "presentation.hpp"
#include <functional>
#include <memory>

namespace chart_api::chart {
class Rendering;
class Inspector {
public:
    // Without a surface the model supports overlay and chart-plane labels.
    explicit Inspector(double tolerance, std::function<void()> wake = {});
    Inspector(Rendering&, double tolerance, std::function<void()> wake = {}, bool profile = false);
    ~Inspector();
    Inspector(const Inspector&) = delete;
    Inspector& operator=(const Inspector&) = delete;
    // A finger covers what it points at. It reaches further than the mouse and
    // prefers the nearest symbol instead of the one painted last.
    void select(Presentation& surface, Point logical, bool finger = false);
    // The next tap starts with the first object, even at the same place on the screen.
    void viewMoved();
    bool track(Presentation& surface, Point logical);
    void inspect(Presentation& surface);
    void next(Presentation& surface, bool full = true);
    void clear(Presentation& surface);
    bool moreAssociations();
    [[nodiscard]] bool hasMoreAssociations() const;
    [[nodiscard]] bool update(Presentation& surface);

    [[nodiscard]] const std::string& label() const;
    [[nodiscard]] const std::string& details() const;
    [[nodiscard]] std::size_t count() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};
} // namespace chart_api::chart
