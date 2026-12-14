// Linux/glibc component probe. Keep allocator instrumentation out of the viewer.
#include "charts/cache.hpp"
#include "enc/feature_model.hpp"
#include "portrayal/chart1_patterns.hpp"
#include "portrayal/portrayal_bundle.hpp"
#include "terrain/height_tile.hpp"
#include "relief/relief_loader.hpp"
#include "raster/raster_tile_cache.hpp"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <malloc.h>
#include <new>
#include <set>

namespace {
std::atomic<std::int64_t> calls{}, live{};

struct Sample {
    std::int64_t allocations = calls.load();
    std::int64_t bytes = live.load();
    std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();

    void report(const char* component) const {
        const auto elapsed = std::chrono::duration<double>(std::chrono::steady_clock::now() - start);
        std::printf("%s new_calls=%ld retained_usable_bytes=%ld seconds=%.6f\n", component,
                    long(calls.load() - allocations), long(live.load() - bytes), elapsed.count());
    }
};
}

void* operator new(std::size_t size) {
    void* ptr = std::malloc(size ? size : 1);
    if (!ptr) throw std::bad_alloc();
    ++calls;
    live += malloc_usable_size(ptr);
    return ptr;
}
void operator delete(void* ptr) noexcept {
    if (ptr) live -= malloc_usable_size(ptr);
    std::free(ptr);
}
void operator delete(void* ptr, std::size_t) noexcept { ::operator delete(ptr); }

int main(int argc, char** argv) {
    using namespace chart;
    if (argc < 3) {
        std::fprintf(stderr, "usage: %s catalogue.zip cell.000 [file.mesh ...]\n", argv[0]);
        return 2;
    }
    std::printf("attribute=%zu feature=%zu link=%zu tile=%zu height=%zu visibility=%zu controller=%zu\n",
                sizeof(FeatureAttribute), sizeof(ChartFeature), sizeof(FeatureLink), sizeof(Tile),
                sizeof(HeightTile), sizeof(VisibilityMetadata), sizeof(VisibilityController));
    const auto catalogue = prepared_catalogue(argv[1]);
    const auto warm = read_chart1_patterns(catalogue, {});
    std::size_t duplicateKeys{}, longKeys{}, keyBytes{};
    for (const auto& [name, code] : catalogue->bytecode) {
        if (!catalogue->rules.contains(name)) continue;
        ++duplicateKeys;
        longKeys += name.size() > 15;
        keyBytes += sizeof(name) + (name.size() > 15 ? name.capacity() + 1 : 0);
    }
    std::printf("duplicate_rule_keys=%zu long_keys=%zu key_bytes=%zu\n", duplicateKeys, longKeys, keyBytes);
    {
        Sample patterns;
        std::array<Chart1Patterns, 8> jobs;
        for (auto& job : jobs) job = read_chart1_patterns(catalogue, {});
        patterns.report("eight_pattern_jobs");
    }
    const std::filesystem::path source(argv[2]);
    (void)readChartDataset(source);
    {
        Sample features;
        const auto dataset = readChartDataset(source);
        features.report("read_dataset");
        std::set<std::string_view> names, types, associations, roles;
        std::size_t count{}, capacity{}, links{}, longNames{}, conversions{};
        for (const auto& feature : dataset.features) {
            types.emplace(feature.sourceType);
            types.emplace(feature.type);
            links += feature.links.size();
            for (const auto& link : feature.links) {
                associations.emplace(link.association);
                roles.emplace(link.role);
            }
            conversions += !feature.conversion.empty();
            for (auto* fields : {&feature.sourceAttributes, &feature.attributes}) {
                count += fields->size();
                capacity += fields->capacity();
                for (const auto& field : *fields) {
                    names.emplace(field.code);
                    longNames += field.code.size() > 15;
                }
            }
        }
        std::printf("associations=%zu roles=%zu\n", associations.size(), roles.size());
        std::printf("features=%zu/%zu types=%zu links=%zu conversions=%zu attributes=%zu/%zu names=%zu long_names=%zu\n",
                    dataset.features.size(), dataset.features.capacity(), types.size(), links, conversions,
                    count, capacity, names.size(), longNames);
    }
    // Isolate identity ownership from raster decoding and filesystem I/O.
    {
        RegionalReliefInputs sources{};
        for (int i = 0; i < 32; ++i) {
            ReliefRaster raster;
            raster.path = "/cache/relief-v1/regional/source-" + std::to_string(i) + ".tif";
            raster.source = "Regional terrain fixture";
            raster.identity = "verified-terrain-generation-" + std::to_string(i);
            sources.rasters.push_back({ReliefProvider::noaaCrm, std::move(raster)});
        }
        Sample snapshots;
        std::array<RegionalReliefInputs, 8> copies;
        for (auto& copy : copies) copy = sources;
        snapshots.report("eight_snapshots_32_sources");
    }
    {
        RasterTileCache cache({});
        RasterTileKey key{std::string(64, 'a'), 9, 0, 0};
        auto tile = std::make_shared<ChartRasterTile>();
        tile->bounds = {0, 0, 128, 128};
        tile->raster = {tile->bounds, 128, 128, std::vector<std::uint8_t>(128 * 128 * 4)};
        (void)cache.lookup(key, tile->bounds, tile->bounds, 128, 128);
        Sample keys;
        for (key.x = 0; key.x < 512; ++key.x) cache.remember(key, tile);
        keys.report("raster_index_512_keys");
        for (key.x = 0; key.x < 512; ++key.x) {
            if (cache.lookup(key, tile->bounds, tile->bounds, 128, 128) != tile) return 1;
        }
    }
    std::vector<Chart> charts;
    Sample meshes;
    for (int i = 3; i < argc; ++i) charts.push_back(readCache(argv[i]));
    meshes.report("decode_meshes");
    std::size_t totals[4][3]{};
    std::size_t tiles{}, corners{}, bytes{}, layouts{};
    for (const auto& chart : charts) {
        for (const auto& tile : chart.tiles) {
            ++tiles;
            corners += tile.vertices.size();
            bytes += tile.vertices.capacityBytes();
            auto& format = totals[static_cast<int>(tile.vertices.format())];
            format[0] += tile.vertices.records();
            format[1] += tile.vertices.indexCount();
            format[2] += tile.vertices.capacityBytes();
            layouts += tile.layoutRanges.size();
        }
    }
    for (const auto& format : totals) {
        std::printf("records=%zu indices=%zu capacity_bytes=%zu\n", format[0], format[1], format[2]);
    }
    std::printf("tiles=%zu corners=%zu vertex_capacity_bytes=%zu layouts=%zu\n", tiles, corners, bytes, layouts);
}
