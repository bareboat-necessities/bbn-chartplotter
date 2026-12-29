/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "terrain/lake_outlines.hpp"
#include "terrain/packed_depth.hpp"
#include "terrain/terrain_store.hpp"
#include "terrain/terrain_trace.hpp"
#include "relief/relief_providers.hpp"

#include <algorithm>
#include <array>
#include <bitset>
#include <cmath>
#include <utility>

namespace chart {
namespace {

// Coordinates in 1/10000 degree. Each exterior is followed by its holes.
// A positive level is a reviewed lake reference, zero is mask only.
struct LakeRing { int west, south, east, north, first, count, level; };
struct LakePoint { int x, y; };
#include "lake_outlines.inc"

constexpr int side = HeightTile::side;
struct Reference {
    int lake{-1};
    float bank{};
};
using Levels = std::array<Reference, side * side>;

// The water and surrounding land must share an origin. Use the same
// reference near each shore (including islands), then fade the offset to
// zero inland. Distances use the same geographic units at every zoom.
// Bound work to segments within 0.25 degrees of the tile.
constexpr int margin = 2500;
void banks(Levels& levels, const LakeRing& ring, int level, double west, double dx,
           const std::array<double,side>& latitude) {
    const auto* points = lakePoints + ring.first;
    auto a = points[ring.count-1];
    for (int k=0;k<ring.count;++k) {
        const auto b = std::exchange(a,points[k]);
        const int left = std::min(a.x,b.x)-margin, right = std::max(a.x,b.x)+margin;
        if (left > west+dx*(side-1) || right < west) continue;
        const int bottom = std::min(a.y,b.y)-margin, top = std::max(a.y,b.y)+margin;
        if (bottom > latitude.front() || top < latitude.back()) continue;
        const double u = b.x-a.x, v = b.y-a.y;
        const double length2 = u*u + v*v;
        if (!length2) continue;
        const int first = std::max(0,static_cast<int>(std::ceil((left-west)/dx)));
        for (int y=0;y<side;++y) {
            if (latitude[y] < bottom || latitude[y] > top) continue;
            for (int x=first;x<side && west+x*dx <= right;++x) {
                auto& knot = levels[y*side+x];
                if (knot.bank >= level*.1f) continue;
                const auto px = west + dx*x - a.x, py = latitude[y] - a.y;
                const double t = std::clamp((px*u+py*v)/length2,0.,1.);
                const double ex = px-t*u, ey = py-t*v;
                const double f = std::clamp((margin-std::sqrt(ex*ex+ey*ey))/(margin-250),0.,1.);
                knot.bank = std::max(knot.bank,static_cast<float>(level*.1*f*f*(3-2*f)));
            }
        }
    }
}

// Scan at the actual geographic latitude of each Mercator lattice row.
// Toggle parity at each crossing (including holes) instead of building a
// polygon or searching every segment separately for each of the 1225 knots.
Levels lakeLevels(TerrainTileId id, std::stop_token stop) {
    const auto nw = toGeographic(terrainTileSample(id,-1,-1));
    const auto se = toGeographic(terrainTileSample(id,side-2,side-2));
    const double south = se.latitude*10000, north = nw.latitude*10000;
    const double dx = std::ldexp(3600000.0 / HeightTile::intervals,-id.zoom);
    // The western halo of column zero is west of -180. Do not wrap it.
    const double west = (id.x*HeightTile::intervals - 1.)*dx - 1800000.;
    Levels result{};
    std::array<double,side> latitude{};
    bool initialized{};
    for (std::size_t r = 0; r < std::size(lakeRings);) {
        const auto& outer = lakeRings[r];
        auto end = r+1;
        while (end < std::size(lakeRings) && lakeRings[end].level < 0) ++end;
        const auto start = std::exchange(r,end);
        const int pad = outer.level ? margin : 0;
        if (outer.north+pad < south || outer.south-pad > north || outer.east+pad < west ||
            outer.west-pad > west + dx*(side-1)) continue;
        if (stop.stop_requested()) return {};
        if (!initialized) {
            for (int y=0;y<side;++y)
                latitude[y] = toGeographic(terrainTileSample(id,0,y-1)).latitude*10000;
            initialized = true;
        }
        if (outer.level)
            for (auto j=start;j<end;++j) banks(result,lakeRings[j],outer.level,west,dx,latitude);
        for (int y=0;y<side;++y) {
            const auto lat = latitude[y];
            if (lat < outer.south || lat >= outer.north) continue;
            std::array<bool,side> changes{};
            for (auto j=start;j<end;++j) {
                const auto& ring = lakeRings[j];
                if (lat < ring.south || lat >= ring.north || ring.east < west ||
                    ring.west > west + dx*(side-1)) continue;
                const auto* points = lakePoints + ring.first;
                auto a = points[ring.count-1];
                for (int k=0;k<ring.count;++k) {
                    const auto b = points[k];
                    if ((a.y > lat) != (b.y > lat)) {
                        const double x = a.x + (lat-a.y)*(b.x-a.x)/(b.y-a.y);
                        const auto column = std::max(0, static_cast<int>(std::ceil((x-west)/dx)));
                        if (column < side) changes[column] = !changes[column];
                    }
                    a = b;
                }
            }
            bool wet{};
            for (int x=0;x<side;++x) {
                wet ^= changes[x];
                if (wet) {
                    auto& level = result[y*side+x].lake;
                    level = std::max(level,outer.level);
                }
            }
        }
    }
    return result;
}

} // namespace

bool lakeOverlayPossible(TerrainTileId id) {
    if (id.zoom < 3 || !validTerrainTileId(id)) return false;
    // A compact conservative index keeps repeated LOD decisions independent
    // of the number of lakes. Mark the halo and adjacent bank as well.
    constexpr int limit = 9;
    static const auto cells = [] {
        std::bitset<1 << (2*limit+1)> bits;
        for (const auto& lake : lakeRings) {
            if (lake.level < 0) continue;
            const double pad = lake.level ? margin : 0;
            const auto nw = toProjected({(lake.west-pad)*.0001,(lake.north+pad)*.0001});
            const auto se = toProjected({(lake.east+pad)*.0001,(lake.south-pad)*.0001});
            for (int z=3;z<=limit;++z) {
                const auto n = 1 << z;
                const auto bound = [n](double p, double delta) {
                    return std::clamp(static_cast<int>(n*(.5+p/worldWidth) + delta),0,n-1);
                };
                constexpr auto extra = 1.0 / HeightTile::intervals;
                const auto left = bound(nw.x,-extra), right = bound(se.x,extra);
                const auto bottom = bound(-se.y,extra);
                for (int y=bound(-nw.y,-extra);y<=bottom;++y)
                    for (int x=left;x<=right;++x) bits.set(n*n+y*n+x);
            }
        }
        return bits;
    }();
    // A certificate measures a child against its parent. If the parent
    // overlaps an outline either level may have been modified.
    const auto z = std::clamp(id.zoom-1,3,limit);
    const auto n = 1 << z, shift = id.zoom-z;
    return cells.test(n*n+(id.y>>shift)*n+(id.x>>shift));
}

bool isLandModel(const SharedName& name) {
    return std::ranges::any_of(reliefProviders(), [&](const auto& provider) {
        return provider.landOnly && name == provider.name;
    });
}

std::shared_ptr<const HeightTile> applyLakeOutlines(std::shared_ptr<const HeightTile> tile,
    std::stop_token stop, const LakeConstraints* constraints) {
    if (!tile || tile->id.zoom < 3) return tile;
    auto levels = lakeLevels(tile->id,stop);
    if (stop.stop_requested()) return {};
    std::shared_ptr<HeightTile> output;
    std::shared_ptr<const HeightTile> world;
    bool triedWorld{};
    for (std::size_t i=0;i<levels.size();++i) {
        if ((levels[i].lake < 0 && !levels[i].bank) || tile->elevations[i] == HeightTile::noData ||
            tile->classification[i] == TerrainSurface::drying || tile->shoreDistance(i)) continue;
        const auto guard = constraints ? (*constraints)[i] : LakeConstraint::none;
        const auto old = tile->sampleSource(i);
        const auto& name = old < tile->contributions.size() ? tile->contributions[old].source : tile->provenance.source;
        const bool surface = isLandModel(name);
        if (!surface && !name.starts_with("GEBCO") && !name.starts_with("ETOPO")) continue;
        const float level = levels[i].lake * .1f;
        if (level < 0 || guard == LakeConstraint::blocked || (level && tile->displayElevation(i) > level + 5)) {
            if (levels[i].bank && !tile->shorePlane(i) && tile->classification[i] == TerrainSurface::land &&
                tile->elevations[i] > 0) {
                if (!output) output = std::make_shared<HeightTile>(*tile);
                if (output->shorePlanes.empty()) output->shorePlanes.resize(levels.size());
                output->shorePlanes[i] = std::min(levels[i].bank,static_cast<float>(tile->displayElevation(i)));
            }
            continue;
        }
        if (!level && (tile->elevations[i] <= 0 || tile->classification[i] != TerrainSurface::land)) continue;
        if (guard == LakeConstraint::water && tile->shorePlane(i)) continue;
        if (!output) output = std::make_shared<HeightTile>(*tile);
        output->classification[i] = TerrainSurface::water;
        if (!level) continue;
        if (output->shorePlanes.empty()) output->shorePlanes.resize(levels.size());
        output->shorePlanes[i] = level;
        if (!surface || guard == LakeConstraint::water) continue;

        // A land DEM often measures only the lake surface. Use the global
        // grid underneath it where available. Preserve its own attribution.
        if (!triedWorld) {
            triedWorld = true;
            try {
                world = installedWorldTerrain(tile->id);
                if (world && world->id != tile->id) world = refinePackedTerrain(*world,tile->id);
            } catch (const std::exception&) {
                terrain_trace::instant("lake_grid_unavailable",tile->id);
            }
        }
        if (!world || world->elevations[i] == HeightTile::noData || world->displayElevation(i) >= level) continue;
        const auto index = world->sampleSource(i);
        if (index >= world->contributions.size()) continue;
        const auto& bed = world->contributions[index];
        if (!bed.source.starts_with("GEBCO")) continue;
        auto& entries = output->contributions;
        auto entry = std::ranges::find_if(entries,[&](const auto& c) {
            return c.source == bed.source && c.generation == bed.generation && c.datum == bed.datum;
        });
        if (entry == entries.end()) {
            if (entries.size() >= HeightTile::maximumContributors) continue;
            entries.push_back(bed);
            entries.back().sampleCount = 0;
            entry = std::prev(entries.end());
        }
        if (output->sampleSources.empty())
            for (std::size_t j=0;j<levels.size();++j) output->sampleSources.push_back(tile->sampleSource(j));
        if (old < entries.size() && entries[old].sampleCount) --entries[old].sampleCount;
        ++entry->sampleCount;
        output->sampleSources[i] = static_cast<std::uint8_t>(entry-entries.begin());
        output->setDisplayElevation(i,world->displayElevation(i));
    }
    if (!output) return tile;
    output->provenance.datumStatus = TerrainDatumStatus::approximate;
    output->provenance.uncertaintyMetres = -1;
    output->maximumError = std::max(tile->maximumError,terrainGeometricError(*output));
    return output;
}

} // namespace chart
