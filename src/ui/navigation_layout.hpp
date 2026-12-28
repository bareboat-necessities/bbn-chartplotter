#pragma once

#include <chart_api/chart/map_types.hpp>

#include <algorithm>
#include <cstddef>

namespace chart::app {

// Logical pixels. Use identical geometry for drawing and touch dispatch.
struct NavigationLayout {
    double right, top, divider, left;
    NavigationLayout(double width, bool gps, bool compass)
        : right(width - 10), top(width < 490 ? 60 : 10),
          divider(right - (compass ? 104 : 0)), left(divider - (gps ? 86 : 0)) {}
    double unitsTop() const { return top + (left < right ? 76 : 0); }
    // The ruler button is below the units badge.
    double rulerTop() const { return unitsTop() + 44; }
    struct Details {
        static constexpr double spacing = 19, halfHeight = 9;
        double x, y, width; // Left edge and middle of the first row.
    };
    // GPS details go below the ruler button, or beside it in a short window.
    // The left edge stays, because the geography panel can end just before it.
    Details details(const Bounds& ruler, double bottom, std::size_t rows) const {
        Details place{right - 218, unitsTop() + 50, 220};
        if (!ruler.valid() || ruler.east <= place.x || ruler.north <= place.y - Details::halfHeight) return place;
        const auto below = ruler.north + 16;
        if (below + Details::spacing * (double(rows) - 1) < bottom) place.y = below;
        else place.width = ruler.west - 8 - place.x;
        return place;
    }
    // The warning about the missing S-101 portrayal in the upper left corner,
    // below the scale badge or beside the geography panel. In a narrow window it
    // goes below the GPS box and the units. Invalid if there is no room.
    [[nodiscard]] Bounds notice(bool scaleBadge, bool units, const Bounds& geography, double bottom) const {
        constexpr double height = 60, widest = 330, narrowest = 170;
        const double west = geography.valid() ? geography.east + 8 : 10;
        double y = scaleBadge && !geography.valid() ? 40 : 6;
        double east = std::min(west + widest, right);
        if (left < right && y + height > top) east = std::min(east, left - 10);
        if (units && y + height > unitsTop()) east = std::min(east, right - 200);
        if (east - west < narrowest) {
            y = unitsTop() + 42;
            east = std::min(west + widest, right - 56); // Beside the ruler button.
        }
        return east - west < narrowest || y + height > bottom ? Bounds{} : Bounds{west, y, east, y + height};
    }
    enum class Target { none, gps, compass };
    Target hit(double x, double y) const {
        if (x < left || x >= right || y < top || y >= top + 70) return Target::none;
        return x < divider ? Target::gps : Target::compass;
    }
};
}
