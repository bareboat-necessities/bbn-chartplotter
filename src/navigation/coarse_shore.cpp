#include "navigation/water.hpp"

namespace chart::navigation {
// Only for chartless positions. Reuse the viewer's clipped land triangles.
// The nearest point of a union is the nearest point among its closed faces.
ShoreResult coarseShore(GeoPoint position, const Chart& coastline) {
    ShoreResult result;
    result.incomplete = true;
    result.origin = position;
    double best = std::numeric_limits<double>::infinity();
    Point nearest{};
    const auto projected = toProjected(position);
    if (std::abs(position.latitude)<=maximumLatitude) for (const auto& tile : coastline.tiles) {
        const auto p = nearestWorldCopy(projected,tile.origin.x);
        auto distance = [&](Point a) { return (a.x-p.x)*(a.x-p.x)+(a.y-p.y)*(a.y-p.y); };
        if (tile.bounds.valid() && distance({std::clamp(p.x,tile.bounds.west,tile.bounds.east),
              std::clamp(p.y,tile.bounds.south,tile.bounds.north)}) >= best) continue;
        auto vertex = [&](std::size_t i) {
            const auto v = tile.vertices[i];
            return Point{tile.origin.x+v.x,tile.origin.y+v.y};
        };
        for (std::size_t i=0; i+2<tile.vertices.size(); i+=3) {
            const Point triangle[]{vertex(i),vertex(i+1),vertex(i+2)};
            bool positive{}, negative{};
            for (int j=0;j<3;++j) {
                const auto a = triangle[j], b = triangle[(j+1)%3];
                const double dx=b.x-a.x, dy=b.y-a.y;
                const auto cross = dx*(p.y-a.y)-dy*(p.x-a.x);
                positive |= cross>0;
                negative |= cross<0;
                if (dx==0 && dy==0) continue;
                const double t=std::clamp(((p.x-a.x)*dx+(p.y-a.y)*dy)/(dx*dx+dy*dy),0.,1.);
                const Point q{a.x+t*dx,a.y+t*dy};
                if (distance(q)<best) { best=distance(q); nearest=q; }
            }
            const auto a=triangle[0], b=triangle[1], c=triangle[2];
            if (positive!=negative && (b.x-a.x)*(c.y-a.y)!=(b.y-a.y)*(c.x-a.x)) {
                best=0; nearest=p; break;
            }
        }
    }
    if (std::isfinite(best)) {
        Land value{toGeographic(nearest),0,{}, {},best==0};
        value.source.metadata.cell = coastline.name;
        if (best>0) {
            const auto g = geodesicInverse(position,value.point);
            value.metres = g.distanceMetres;
            value.bearingTrue = g.initialBearingDegrees;
        }
        result.land = std::move(value);
    }
    result.updated = std::chrono::system_clock::now();
    return result;
}
}
