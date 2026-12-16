// Count resident vector capacities and exact visibility repetitions in prepared meshes.
#include "charts/cache.hpp"
#include "raster/raster_tile_cache.hpp"
#include "terrain/terrain_store.hpp"
#include <iostream>
#include <set>
#include <tuple>

int main(int argc, char** argv) {
    using namespace chart;
    const auto key = [](const VisibilityMetadata& v) {
        return std::tuple{v.feature,v.parent,v.sourceScale,v.ruleScale,v.fallbackMpp,v.compilationMpp,
            v.category,v.source,v.mandatory,v.dependentGeometry,v.ruleOverridesSource,v.isolatedSounding};
    };
    std::size_t tiles{}, controllers{}, supports{}, ranges{}, empty{}, reserved{}, unique{};
    for (int i = 1; i < argc; ++i) {
        const auto chart = readCache(argv[i]);
        for (const auto& t : chart.tiles) {
            ++tiles;
            std::set<decltype(key({}))> keys;
            for (const auto& r : t.layoutRanges) keys.insert(key(r.visibility));
            unique += keys.size();
            ranges += t.layoutRanges.size();
            controllers += t.visibilityControllers.size();
            for (const auto& c : t.visibilityControllers) supports += c.support != VisibilityMetadata{};
            const auto count = [&](const auto& v) {
                empty += v.empty();
                reserved += v.capacity() * sizeof(typename std::decay_t<decltype(v)>::value_type);
            };
            count(t.layoutRanges);
            count(t.visibilityControllers);
            count(t.featureRanges);
            count(t.reliefRanges);
        }
    }
    std::cout << "tiles " << tiles << " layout " << ranges << " per-tile-unique " << unique
              << " controllers " << controllers << " nonempty-support " << supports << " empty-vectors " << empty
              << " capacity-bytes " << reserved << " visibility-bytes " << sizeof(VisibilityMetadata)
              << " raster-key " << sizeof(RasterTileKey) << " height " << sizeof(HeightTile)
              << " provenance " << sizeof(HeightTile::provenance) << '\n';
}
