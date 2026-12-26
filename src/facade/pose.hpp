#pragma once
#include "core/coordinates.hpp"
#include "navigation/orientation.hpp"
namespace chart::navigation {
inline View vesselView(View view, Orientation* orientation, const Snapshot& vessel, Fix fix, double elapsed,
                       bool follow, double lookAheadSeconds) {
    if (orientation)
        view.rotation = orientation->step(view.rotation, vessel, fix, elapsed);
    const auto& s = vessel.state;
    if (follow && s.position && fix != Fix::lost && fix != Fix::stale) {
        GeoPoint point{s.position->longitude, s.position->latitude};
#ifndef BBN_CHART_CAMERA_ONLY
        if (lookAheadSeconds && s.courseTrue && s.speedMetresPerSecond)
            point = geodesicDirect(point, *s.courseTrue, *s.speedMetresPerSecond * lookAheadSeconds);
#else
        (void)lookAheadSeconds;
#endif
        view.center = nearestWorldCopy(toProjected(point), view.center.x);
    }
    return view;
}
} // namespace chart::navigation
