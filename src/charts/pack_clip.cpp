#include "charts/pack_clip.hpp"
#include "core/coordinates.hpp"
#include <geos_c.h>
#include <stdexcept>

namespace chart {
namespace {
struct Face {
    std::array<Point, 3> corners;
    Bounds bounds;
};

double side(Point a, Point b, Point p) {
    return (b.x-a.x)*(p.y-a.y) - (b.y-a.y)*(p.x-a.x);
}

Vertex interpolate(Vertex a, Vertex b, double fraction) {
    const auto t = static_cast<float>(fraction);
    return {std::lerp(a.x,b.x,t), std::lerp(a.y,b.y,t), std::lerp(a.offsetX,b.offsetX,t),
            std::lerp(a.offsetY,b.offsetY,t), a.rgba, std::lerp(a.u,b.u,t),
            std::lerp(a.v,b.v,t), std::lerp(a.offsetScale,b.offsetScale,t)};
}

// Clip triangles against disjoint convex faces. A symbol quad's vertices
// share one chart position, so keep its pixel offsets and admit it only once.
void clipTile(Tile& tile, std::span<const Face> faces, std::stop_token stop) {
    const auto position = [&](Vertex v) { return Point{tile.origin.x+v.x, tile.origin.y+v.y}; };
    if (tile.vertices.size() % 3) throw std::runtime_error("Invalid packed tile triangle count");
    std::vector<std::uint32_t> offsets(tile.vertices.size()/3+1);
    std::vector<Vertex> vertices;
    for (std::size_t i = 0; i < tile.vertices.size(); i += 3) {
        if (i % 3072 == 0 && stop.stop_requested()) throw std::runtime_error("Pack clipping canceled");
        offsets[i/3] = static_cast<std::uint32_t>(vertices.size());
        const auto triangle = tile.vertices.triangle(i);
        Bounds bounds;
        for (auto v : triangle) bounds.include(position(v));
        for (const auto& face : faces) {
            if (!face.bounds.intersects(bounds)) continue;
            std::array<Vertex, 8> polygon{}, next{};
            std::copy(triangle.begin(), triangle.end(), polygon.begin());
            int count = 3;
            bool whole = true;
            for (int e = 0; e < 3 && count; ++e) {
                const auto distance = [&](Vertex v) {
                    return side(face.corners[e], face.corners[(e+1)%3], position(v));
                };
                int n = 0;
                auto prev = polygon[count-1];
                auto d = distance(prev);
                for (int j = 0; j < count; ++j) {
                    const auto curr = polygon[j];
                    const auto f = distance(curr);
                    if ((f < 0 && d > 0) || (f > 0 && d < 0))
                        next.at(n++) = interpolate(prev, curr, d/(d-f));
                    if (f >= 0) next.at(n++) = curr;
                    else whole = false;
                    prev = curr;
                    d = f;
                }
                count = n;
                std::copy_n(next.begin(), count, polygon.begin());
            }
            for (int j = 2; j < count; ++j) {
                // Rounding intersections back to floats can collapse a sliver.
                // Never let a zero-area coverage triangle claim every point.
                if (tile.order == coverageTileOrder &&
                    side(position(polygon[0]), position(polygon[j-1]), position(polygon[j])) == 0) continue;
                vertices.insert(vertices.end(), {polygon[0], polygon[j-1], polygon[j]});
            }
            if (whole) break;
        }
    }
    offsets.back() = static_cast<std::uint32_t>(vertices.size());
    // Range offsets refer to the expanded stream, even for indexed meshes.
    auto remap = [&](auto& ranges) {
        std::erase_if(ranges, [&](auto& range) {
            const auto first = offsets.at(range.firstVertex/3);
            const auto end = offsets.at((range.firstVertex+range.vertexCount)/3);
            range.firstVertex = first;
            range.vertexCount = end-first;
            return first == end;
        });
    };
    remap(tile.layoutRanges);
    remap(tile.featureRanges);
    remap(tile.reliefRanges);
    tile.vertices = TileVertices(std::move(vertices));
}
} // namespace

void clipPackPage(Chart& page, std::span<const std::shared_ptr<const std::string>> regions,
                  std::stop_token stop) {
    if (regions.empty() || page.tiles.empty()) return;
    const std::unique_ptr<GEOSContextHandle_HS, decltype(&GEOS_finish_r)> context(GEOS_init_r(), GEOS_finish_r);
    auto ctx = context.get();
    if (!ctx) throw std::runtime_error("Cannot initialize pack geometry");
    const auto destroy = [ctx](GEOSGeometry* g) { GEOSGeom_destroy_r(ctx, g); };
    using Geometry = std::unique_ptr<GEOSGeometry, decltype(destroy)>;
    const auto own = [&](GEOSGeometry* g) {
        if (!g) throw std::runtime_error("Cannot clip chart pack geometry");
        return Geometry(g, destroy);
    };
    const auto rectangle = [&](Bounds b) {
        return own(GEOSGeom_createRectangle_r(ctx,b.west,b.south,b.east,b.north));
    };
    const auto close = [ctx](GEOSGeoJSONReader* r) { GEOSGeoJSONReader_destroy_r(ctx,r); };
    std::unique_ptr<GEOSGeoJSONReader, decltype(close)> reader(GEOSGeoJSONReader_create_r(ctx), close);
    if (!reader) throw std::runtime_error("Cannot read chart pack coverage");
    auto region = own(GEOSGeom_createEmptyPolygon_r(ctx));
    for (const auto& json : regions) {
        auto part = own(GEOSGeoJSONReader_readGeometry_r(ctx,reader.get(),json->c_str()));
        region.reset(own(GEOSUnion_r(ctx, region.get(), part.get())).release());
    }

    Bounds extent;
    for (const auto& tile : page.tiles) extent.merge(tile.bounds);
    if (!extent.valid()) return;
    const Bounds area{extent.west/metersPerDegree, toGeographic({0,extent.south}).latitude,
                      extent.east/metersPerDegree, toGeographic({0,extent.north}).latitude};
    if (GEOSCovers_r(ctx, region.get(), rectangle(area).get()) == 1) return;
    // An empty clipped page may still retain its original envelope for
    // paging. Never fall back to that envelope for picking or chart keys.
    // A whole cell is still a whole cell. Creating an artificial mesh
    // page here also clips the pixel offsets of edge labels in the shader,
    // even far from the actual regional boundary.
    page.packClipped = true;

    // Bound projection and triangulation work to this page. Subdivide long
    // sloping geographic segments before projecting them into Mercator.
    const auto window = rectangle({area.west-.001, area.south-.001, area.east+.001, area.north+.001});
    auto cut = own(GEOSIntersection_r(ctx, region.get(), window.get()));
    if (GEOSisEmpty_r(ctx,cut.get()) == 1 || GEOSGeom_getDimensions_r(ctx,cut.get()) < 2) {
        page.tiles.clear();
        return;
    }
    auto dense = own(GEOSDensify_r(ctx, cut.get(), .05));
    auto projected = own(GEOSGeom_transformXY_r(ctx, dense.get(), [](double* x, double* y, void*) {
        const auto point = mercator(*x,*y);
        *x = point.x;
        *y = point.y;
        return 1;
    }, nullptr));
    // Remove the extra points along straight edges before triangulating.
    auto simple = own(GEOSTopologyPreserveSimplify_r(ctx, projected.get(), .01));
    auto mesh = own(GEOSConstrainedDelaunayTriangulation_r(ctx, simple.get()));
    std::vector<Face> faces;
    const int size = GEOSGetNumGeometries_r(ctx, mesh.get());
    for (int i = 0; i < size; ++i) {
        const auto* ring = GEOSGetExteriorRing_r(ctx,GEOSGetGeometryN_r(ctx,mesh.get(),i));
        if (!ring) throw std::runtime_error("Missing pack triangle ring");
        const auto* seq = GEOSGeom_getCoordSeq_r(ctx,ring);
        if (!seq) throw std::runtime_error("Missing pack triangle coordinates");
        auto& face = faces.emplace_back();
        for (unsigned k = 0; k < 3; ++k) {
            auto& p = face.corners[k];
            if (!GEOSCoordSeq_getXY_r(ctx,seq,k,&p.x,&p.y)) throw std::runtime_error("Invalid pack triangle");
            face.bounds.include(p);
        }
        auto& p = face.corners;
        if (side(p[0],p[1],p[2]) < 0) std::swap(p[0],p[1]);
    }
    std::vector<Face> nearby;
    for (auto& tile : page.tiles) {
        if (stop.stop_requested()) throw std::runtime_error("Pack clipping canceled");
        if (tile.vertices.empty()) continue;
        const auto box = rectangle(tile.bounds);
        if (GEOSCovers_r(ctx,simple.get(),box.get()) == 1) continue;
        if (GEOSDisjoint_r(ctx,simple.get(),box.get()) == 1) {
            tile.vertices = TileVertices{};
            continue;
        }
        nearby.clear();
        for (const auto& face : faces) if (face.bounds.intersects(tile.bounds)) nearby.push_back(face);
        if (nearby.empty()) tile.vertices = TileVertices{};
        else clipTile(tile, nearby, stop);
    }
    std::erase_if(page.tiles, [](const Tile& tile) { return tile.vertices.empty(); });
}
} // namespace chart
