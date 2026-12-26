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
    for (double width : {240., 320., 420., 480., 490., 640., 800., 1280., 2560.}) {
        for (int bits = 0; bits < 32; ++bits) {
            const Layout b(width, bits & 1, bits & 2);
            const bool badge = bits & 4, units = bits & 16;
            const chart::Bounds geography = bits & 8 ? chart::Bounds{8, 40, 290, 540} : chart::Bounds{};
            const auto notice = b.notice(badge, units, geography, 700);
            check(notice.valid() || width < (geography.valid() ? 800 : 320));
            if (!notice.valid()) continue;
            check(notice.west >= 10 && notice.east <= b.right && notice.south >= 6 && notice.north <= 700);
            check(!geography.valid() || !notice.intersects(geography));
            check(!badge || !notice.intersects({10, 6, 280, 36}));
            check(b.left >= b.right || !notice.intersects({b.left, b.top, b.right, b.top + 70}));
            check(!units || !notice.intersects({b.right - 190, b.unitsTop(), b.right, b.unitsTop() + 36}));
            check(!b.notice(badge, units, geography, notice.north - 1).valid());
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
