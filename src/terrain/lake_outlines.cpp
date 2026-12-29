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
using Levels = std::array<int, side * side>;

// Scan at the actual geographic latitude of each Mercator lattice row.
// Toggle parity at each crossing (including holes) instead of building a
// polygon or searching every segment separately for each of the 1225 knots.
Levels lakeLevels(TerrainTileId id, std::stop_token stop) {
    const auto nw = toGeographic(terrainTileSample(id,-1,-1));
    const auto se = toGeographic(terrainTileSample(id,side-2,side-2));
    const double west = nw.longitude*10000, south = se.latitude*10000, north = nw.latitude*10000;
    const double dx = std::ldexp(3600000.0 / HeightTile::intervals,-id.zoom);
    Levels result{};
    result.fill(-1);
    std::array<double,side> latitude{};
    bool initialized{};
    for (std::size_t r = 0; r < std::size(lakeRings);) {
        const auto& outer = lakeRings[r];
        auto end = r+1;
        while (end < std::size(lakeRings) && lakeRings[end].level < 0) ++end;
        const auto start = std::exchange(r,end);
        if (outer.north < south || outer.south > north || outer.east < west ||
            outer.west > west + dx*(side-1)) continue;
        if (stop.stop_requested()) return {};
        if (!initialized) {
            for (int y=0;y<side;++y)
                latitude[y] = toGeographic(terrainTileSample(id,0,y-1)).latitude*10000;
            initialized = true;
        }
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
                if (wet) result[y*side+x] = outer.level;
            }
        }
    }
    return result;
}

} // namespace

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
        if (levels[i] < 0 || tile->elevations[i] == HeightTile::noData ||
            tile->classification[i] == TerrainSurface::drying || tile->shoreDistance(i)) continue;
        const auto guard = constraints ? (*constraints)[i] : LakeConstraint::none;
        if (guard == LakeConstraint::blocked) continue;
        const auto old = tile->sampleSource(i);
        const auto& name = old < tile->contributions.size() ? tile->contributions[old].source : tile->provenance.source;
        const bool surface = isLandModel(name);
        if (!surface && !name.starts_with("GEBCO") && !name.starts_with("ETOPO")) continue;
        const float level = levels[i] * .1f;
        if (!level && (tile->elevations[i] <= 0 || tile->classification[i] != TerrainSurface::land)) continue;
        if (level && tile->displayElevation(i) > level + 5) continue;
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
