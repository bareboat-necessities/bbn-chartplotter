#include "navigation/water.hpp"
#include <stdexcept>

namespace {
void check(bool ok) { if (!ok) throw std::runtime_error("shoreline test failed"); }
}

int main() {
    using namespace chart;
    Chart island{};
    Tile triangle{};
    triangle.vertices = {{-500,0},{500,0},{0,500}};
    island.tiles.push_back(triangle);
    const auto test = [&](double longitude, double latitude) {
        auto& tile = island.tiles.front();
        tile.origin = toProjected({longitude,latitude});
        auto at = [&](double y) { return toGeographic({tile.origin.x,tile.origin.y+y}); };
        auto result = navigation::coarseShore(at(-100),island);
        check(result.incomplete && result.land && !result.land->inside);
        check(geodesicInverse(result.land->point,at(0)).distanceMetres<.001);
        check(result.land->metres>0 && result.land->metres<=101);
        check(result.land->bearingTrue && std::abs(std::remainder(*result.land->bearingTrue,360.))<.01);
        auto inside = navigation::coarseShore(at(100),island);
        check(inside.land && inside.land->inside && inside.land->metres==0 && !inside.land->bearingTrue);
    };
    test(0,0);
    test(180,0);
    test(15,78);
    check(!navigation::coarseShore({0,0}, Chart{}).land);
}
