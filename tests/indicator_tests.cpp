#include "ui/navigation_layout.hpp"
#include "navigation/indicators.hpp"
#include <stdexcept>

int main() {
    using namespace chart::navigation;
    auto check = [](bool ok) { if (!ok) throw std::runtime_error("indicator regression"); };
    check(!magnification(0, 100) && !magnification(10, 0));
    check(magnification(40000, 8000)->factor == 5);
    check(magnification(2, 1)->level == ZoomLevel::normal);
    check(magnification(201, 100)->level == ZoomLevel::enlarged);
    check(magnification(4, 1)->level == ZoomLevel::warning);
    check(magnification(10, 1)->level == ZoomLevel::extreme);
    check(magnification(399, 100, ZoomLevel::warning)->level == ZoomLevel::warning);
    check(magnification(380, 100, ZoomLevel::warning)->level == ZoomLevel::enlarged);
    check(magnification(979, 100, ZoomLevel::extreme)->level == ZoomLevel::extreme);
    check(magnification(969, 100, ZoomLevel::extreme)->level == ZoomLevel::warning);
    check(magnificationText(2.04) == "2.0" && magnificationText(9.94) == "9.9");
    check(magnificationText(9.96) == "10" && magnificationText(45.3) == "45");
    using Layout = chart::app::NavigationLayout;
    for (double width : {240., 480., 490., 800., 1280., 2560.}) {
        for (bool gps : {false,true}) for (bool compass : {false,true}) {
            Layout b(width,gps,compass);
            check(b.left >= 280 || b.top > 50);
            check(b.hit(width-40,b.top+35) == (compass ? Layout::Target::compass :
                  gps ? Layout::Target::gps : Layout::Target::none));
            if (gps) check(b.hit(b.divider-1,b.top) == Layout::Target::gps);
            check(b.hit(b.left-1,b.top) == Layout::Target::none);
            check(b.hit(b.left,b.unitsTop()) == Layout::Target::none);
        }
    }
    Units u;
    check(u.label().empty());
    u.add(printedUnit("METROS"));
    check(u.label() == "METERS");
    u.add(printedUnit("FEET"));
    check(u.label() == "MIXED UNITS");
    Units unknown;
    unknown.add(printedUnit(""));
    check(unknown.label() == "UNITS UNKNOWN");
}
