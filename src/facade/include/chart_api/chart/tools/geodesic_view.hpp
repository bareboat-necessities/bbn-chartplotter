#pragma once

#include <chart_api/chart/drawing.hpp>
#include <algorithm>
#include <span>
#include <utility>

namespace chart {

// Reuse chart paths while the viewport stays in the refined area at a similar scale.
class GeodesicView {
    GeodesicPathOptions options;
    double scale{};

  public:
    // True when previously drawn paths need to be sampled again.
    bool update(View view, Point size) {
        const auto viewport = displayedSize(view, size);
        if (options.focus.valid() && view.metersPerPixel >= scale * 0.7 && view.metersPerPixel <= scale * 2 &&
            options.focus.contains(viewportBounds(view, viewport)))
            return false;
        scale = view.metersPerPixel;
        // 0.35 px at this scale stays below half a pixel until the next refinement.
        options.tolerance = 0.35 * scale;
        options.focus = viewportBounds(view, viewport, std::max(viewport.x, viewport.y) * 0.75);
        return true;
    }

    [[nodiscard]] OverlayPaths leg(GeoPoint from, GeoPoint to) const {
        return {geodesicPieces(from, to, options)};
    }

    [[nodiscard]] OverlayPaths route(std::span<const chart_api::chart::GeoPosition> points) const {
        OverlayPaths line;
        for (size_t i = 1; i < points.size(); ++i) {
            auto a = points[i - 1], b = points[i];
            auto segment = leg({a.longitude, a.latitude}, {b.longitude, b.latitude});
            for (auto &piece : segment.paths)
                line.paths.push_back(std::move(piece));
        }
        return line;
    }
};

} // namespace chart
