#pragma once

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
    enum class Target { none, gps, compass };
    Target hit(double x, double y) const {
        if (x < left || x >= right || y < top || y >= top + 70) return Target::none;
        return x < divider ? Target::gps : Target::compass;
    }
};
}
