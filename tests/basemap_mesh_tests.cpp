/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "charts/basemap_mesh.hpp"
#include "charts/cache.hpp"
#include "scheduler/resource_manager.hpp"
#include "util/gdal_registration.hpp"

#include <gdal_priv.h>
#include <ogrsf_frmts.h>
#include <sqlite3.h>

#include <iostream>
#include <stdexcept>
#include <string_view>

#include <unistd.h>

namespace {

using namespace chart;
namespace fs = std::filesystem;

void require(bool value, const char* message) {
    if (!value) throw std::runtime_error(message);
}

class Directory {
public:
    Directory() {
        auto pattern = (fs::temp_directory_path() / "bbn-basemap-mesh-XXXXXX").string();
        if (!::mkdtemp(pattern.data())) throw std::runtime_error("Cannot create basemap test directory");
        path = pattern;
    }

    ~Directory() {
        std::error_code ignored;
        fs::remove_all(path, ignored);
    }

    fs::path path;
};

void writePolygon(OGRLayer& layer, const OGRPolygon& polygon) {
    const std::unique_ptr<OGRFeature, decltype(&OGRFeature::DestroyFeature)> feature(
        OGRFeature::CreateFeature(layer.GetLayerDefn()), OGRFeature::DestroyFeature);
    require(feature->SetGeometry(&polygon) == OGRERR_NONE, "Could not create fixture feature geometry");
    require(layer.CreateFeature(feature.get()) == OGRERR_NONE, "Could not add fixture feature");
}

void addPolygon(OGRLayer& layer, std::initializer_list<Point> exterior,
                std::initializer_list<std::initializer_list<Point>> interiors = {}) {
    const auto ring = [](std::initializer_list<Point> points) {
        OGRLinearRing value;
        for (const auto point : points) value.addPoint(point.x, point.y);
        value.closeRings();
        return value;
    };
    OGRPolygon polygon;
    auto shell = ring(exterior);
    require(polygon.addRing(&shell) == OGRERR_NONE, "Could not add fixture polygon shell");
    for (const auto& interior : interiors) {
        auto hole = ring(interior);
        require(polygon.addRing(&hole) == OGRERR_NONE, "Could not add fixture polygon hole");
    }
    writePolygon(layer, polygon);
}

auto createShapefile(const fs::path& path, int epsg = 4326) {
    registerGdalDrivers();
    fs::create_directories(path.parent_path());
    const auto driver = GetGDALDriverManager()->GetDriverByName("ESRI Shapefile");
    require(driver != nullptr, "No shapefile fixture driver");
    std::unique_ptr<GDALDataset, decltype(&GDALClose)> dataset(
        driver->Create(path.c_str(), 0, 0, 0, GDT_Unknown, nullptr), GDALClose);
    require(dataset != nullptr, "Could not create shapefile fixture");
    OGRSpatialReference crs;
    require(crs.importFromEPSG(epsg) == OGRERR_NONE, "Could not set shapefile fixture CRS");
    crs.SetAxisMappingStrategy(OAMS_TRADITIONAL_GIS_ORDER);
    auto* layer = dataset->CreateLayer(path.stem().c_str(), &crs, wkbPolygon, nullptr);
    require(layer != nullptr, "Could not create polygon fixture layer");
    return dataset;
}

void createFixture(const fs::path& path, bool replacement = false, int epsg = 4326, bool dense = false) {
    const auto dataset = createShapefile(path, epsg);
    auto* layer = dataset->GetLayer(0);
    if (dense) {
        for (int j = 0; j < 96; ++j) {
            for (int i = 0; i < 128; ++i) {
                const auto x = 10.001 + i * 0.0018;
                const auto y = 10.001 + j * 0.0021;
                addPolygon(*layer, {{x, y}, {x + 0.001, y}, {x + 0.001, y + 0.001}, {x, y + 0.001}});
            }
        }
        return;
    }
    if (replacement) {
        addPolygon(*layer, {{54, 2}, {56, 2}, {56, 4}, {54, 4}});
        return;
    }
    addPolygon(*layer, {{-8, -6}, {8, -6}, {8, 6}, {-8, 6}}, {{{-4, -3}, {-4, 3}, {4, 3}, {4, -3}}});
    addPolygon(*layer, {{-0.6, -0.5}, {0.6, -0.5}, {0.6, 0.5}, {-0.6, 0.5}});
    addPolygon(*layer, {{-160, 10}, {160, 10}, {160, 11}, {-160, 11}});
    addPolygon(*layer, {{179.4, 35}, {-179.4, 35}, {-179.4, 36}, {179.4, 36}});
    addPolygon(*layer, {{179.9995, 32}, {-179.9995, 32}, {-179.9995, 33}, {179.9995, 33}});
    addPolygon(*layer, {{20, 84}, {21, 84}, {21, 88}, {20, 88}});
    addPolygon(*layer, {{12.01, 5.01}, {12.23, 5.01}, {12.23, 5.08}, {12.09, 5.08},
                        {12.09, 5.16}, {12.23, 5.16}, {12.23, 5.23}, {12.01, 5.23}},
                       {{{12.12, 5.025}, {12.12, 5.065}, {12.19, 5.065}, {12.19, 5.025}},
                        {{12.12, 5.175}, {12.12, 5.215}, {12.19, 5.215}, {12.19, 5.175}}});
    addPolygon(*layer, {{0, 80.005}, {0.1, 80.1051}, {0.2, 80.205}, {0.02, 80.015}});
}

BasemapPage pageAt(const BasemapMeshStore& store, BasemapResolution resolution, double lon, double lat) {
    const auto point = mercator(lon, lat);
    const auto selected = store.pages(resolution, {point.x - 0.01, point.y - 0.01,
                                                   point.x + 0.01, point.y + 0.01}, 64);
    require(!selected.empty(), "No basemap page for the requested point");
    const Bounds position{point.x, point.y, point.x, point.y};
    for (const auto& page : selected) {
        if (page.bounds.contains(position)) return page;
    }
    throw std::runtime_error("No basemap page covers the requested point");
}

bool hasLand(const Chart& page, double lon, double lat) {
    const auto point = mercator(lon, lat);
    const auto side = [](Point a, Point b, Point p) {
        return (b.x - a.x) * (p.y - a.y) - (b.y - a.y) * (p.x - a.x);
    };
    for (const auto& tile : page.tiles) {
        if (tile.layer != ChartLayer::basemapLand) continue;
        const auto vertex = [&](std::size_t index) {
            return Point{tile.origin.x + tile.vertices[index].x, tile.origin.y + tile.vertices[index].y};
        };
        for (std::size_t index = 0; index < tile.vertices.size(); index += 3) {
            const auto a = vertex(index), b = vertex(index + 1), c = vertex(index + 2);
            const auto first = side(a, b, point), second = side(b, c, point), third = side(c, a, point);
            if ((first >= 0 && second >= 0 && third >= 0) || (first <= 0 && second <= 0 && third <= 0)) return true;
        }
    }
    return false;
}

template <typename Work>
void rejects(Work&& work, const char* message) {
    bool failed{};
    try {
        work();
    } catch (const std::exception&) {
        failed = true;
    }
    require(failed, message);
}

BasemapSource fixtureSource(const fs::path& source, BasemapResolution resolution, std::string version,
                            bool wrapAntimeridian = false) {
    return {resolution, source, version, version, "© OpenStreetMap contributors", "ODbL-1.0", 0, fs::file_size(source),
            wrapAntimeridian};
}

void checkGeometry(const BasemapMeshStore& store, const ResourceManager& resources) {
    constexpr auto resolution = BasemapResolution::full;
    const auto read = [&](double lon, double lat) {
        return store.read(pageAt(store, resolution, lon, lat), &resources);
    };
    require(hasLand(read(5.1, 1.1), 5.1, 1.1), "Expected land outside the lake");
    require(!hasLand(read(2.1, 1.1), 2.1, 1.1), "A polygon hole was filled with land");
    require(hasLand(read(-0.1, -0.1), -0.1, -0.1), "Island lost on the west of a tile seam");
    require(hasLand(read(0.1, -0.1), 0.1, -0.1), "Island lost on the east of a tile seam");
    require(hasLand(read(179.8, 35.1), 179.8, 35.1), "Antimeridian polygon missing east of Greenwich");
    require(hasLand(read(-179.8, 35.1), -179.8, 35.1), "Antimeridian polygon missing west of Greenwich");
    require(hasLand(read(-179.9998, 32.1), -179.9998, 32.1), "Narrow antimeridian island was inverted");
    const auto middle = read(0.1, 35.1);
    require(!hasLand(middle, 0.1, 35.1), "An antimeridian polygon covered its inverse");
    require(middle.tiles.size() == 1 && middle.tiles.front().layer == ChartLayer::basemapWater &&
            middle.tiles.front().vertices.size() == 6, "Empty ocean partition was not cheap opaque water");
    require(hasLand(read(20.1, 85), 20.1, 85), "A polar polygon vanished inside projection limits");
    const auto concave = read(12.05, 5.12);
    require(hasLand(concave, 12.05, 5.12) && hasLand(concave, 12.21, 5.04) &&
            hasLand(concave, 12.21, 5.19), "Triangulation lost sections of a concave polygon");
    require(!hasLand(concave, 12.15, 5.12) && !hasLand(concave, 12.16, 5.045) &&
            !hasLand(concave, 12.16, 5.195), "Triangulation filled a concavity or a polygon hole");
    const auto projectedQuad = read(0.1, 80.102);
    require(hasLand(projectedQuad, 0.1, 80.102) && !hasLand(projectedQuad, 0.1, 80.10535),
            "A quadrilateral that became concave when projected used an outside diagonal");
    const auto east = mercator(179.8, 35.1);
    const auto wrapped = store.pages(resolution, {east.x - 10, east.y - 10, east.x + 50'000, east.y + 10}, 64);
    require(std::ranges::any_of(wrapped, [](const auto& page) { return page.bounds.west < -19'000'000; }) &&
            std::ranges::any_of(wrapped, [](const auto& page) { return page.bounds.east > 19'000'000; }),
            "A wrapped viewport did not select both sides of 180 degrees");
    ChartCacheReadStatistics stats;
    const auto before = resources.snapshot().cpuBytes;
    {
        const auto held = store.read(pageAt(store, resolution, 5.1, 1.1), &resources, {}, &stats);
        require(held.managedMemory && resources.snapshot().cpuBytes > before, "Decoded basemap page was not charged");
    }
    require(resources.snapshot().cpuBytes == before, "Released geometry retained its reservation");
    require(stats.compressedBytesRead > 0 && stats.tileFramesRead > 0, "Missing mesh I/O statistics");
}

void modifyDatabase(const fs::path& path, const char* command) {
    sqlite3* db{};
    const auto result = sqlite3_open_v2(path.c_str(), &db, SQLITE_OPEN_READWRITE, nullptr);
    const auto updated = result == SQLITE_OK ? sqlite3_exec(db, command, nullptr, nullptr, nullptr) : result;
    sqlite3_close(db);
    require(updated == SQLITE_OK, "Could not modify the fixture database");
}

void checkSubdivision(const fs::path& path, const ResourceManager& resources) {
    const auto input = path / "dense" / "basemap_full.shp";
    const auto cache = path / "cache-dense";
    createFixture(input, false, 4326, true);
    constexpr auto full = BasemapResolution::full;
    const auto stats = prepareBasemap(cache, fixtureSource(input, full, "dense-fixture"), 3, resources);
    require(stats.pages == 4 && stats.vertices > 65'535, "Dense logical tile did not split into four mesh leaves");
    const BasemapMeshStore store(cache);
    const auto southWest = mercator(10.0008, 10.0008);
    const auto northEast = mercator(10.22, 10.22);
    const auto reduced = store.pages(full, {southWest.x, southWest.y, northEast.x, northEast.y}, 8);
    require(reduced.size() == 4, "Viewport did not discover the four disjoint mesh leaves");
    for (const auto& page : reduced) {
        require(page.subdivision != 1, "A dense parent page leaked into the pageable index");
        const auto decoded = store.read(page, &resources);
        require(decoded.tiles.front().bounds == page.bounds && decoded.tiles.front().layer == ChartLayer::basemapWater,
                "A subdivided page lacks its exact water coverage");
        require(decoded.tiles.back().vertices.size() <= 65'535, "A subdivided land page exceeds the geometry limit");
    }
    require(hasLand(store.read(pageAt(store, full, 10.0015, 10.0015), &resources), 10.0015, 10.0015),
            "Existing land geometry was lost while splitting a dense page");
    require(!hasLand(store.read(pageAt(store, full, 10.0023, 10.0015), &resources), 10.0023, 10.0015),
            "Water between clipped islets was filled with land");

    const auto left = pageAt(store, full, 10.01, 10.01);
    const auto right = pageAt(store, full, 10.24, 10.01);
    const auto start = mercator(10.15, 10.01);
    const auto end = mercator(10.04, 10.01);
    const auto aroundWorld = store.pages(full, {start.x, start.y - 1, end.x + worldWidth, end.y + 1}, 2000);
    require(left.x == right.x && left.subdivision != right.subdivision &&
            std::ranges::count(aroundWorld, left) == 1 && std::ranges::count(aroundWorld, right) == 1,
            "A broad wrapped viewport omitted or duplicated a split leaf across world copies");
    const auto fullWorld = store.pages(full, {start.x, start.y - 1, start.x + worldWidth, start.y + 1}, 2000);
    require(std::ranges::count(fullWorld, left) == 1 && std::ranges::count(fullWorld, right) == 1,
            "A full-world viewport omitted or duplicated a split leaf");
}

void requireQuarterDegreeGrid(const BasemapMeshStore& store) {
    const auto page = pageAt(store, BasemapResolution::full, 0.1, 0.1);
    require(std::abs((page.bounds.east - page.bounds.west) / metersPerDegree - 0.25) < 1e-5,
            "Expected a quarter-degree Full mesh");
}

void checkDenseGridFallback(const fs::path& path) {
    constexpr auto full = BasemapResolution::full;
    using Stage = BasemapPreparationProgress::Stage;
    const auto input = path / "dense-grid" / "basemap_full.shp";
    const auto original = path / "dense-grid-before" / "basemap_full.shp";
    const auto cache = path / "cache-dense-grid";
    createFixture(original, true);
    {
        const auto dataset = createShapefile(input);
        auto* layer = dataset->GetLayer(0);
        // 72,000 vertices in a single terminal half-degree subdivision.
        // The legacy grid can divide the same area at least once more.
        for (int j = 0; j < 100; ++j) {
            for (int i = 0; i < 120; ++i) {
                const auto x = 10.0001 + i * 0.000062;
                const auto y = 0.0001 + j * 0.000074;
                addPolygon(*layer, {{x, y}, {x + 0.000028, y},
                                    {x + 0.000028, y + 0.000028}, {x, y + 0.000028}});
            }
        }
    }

    const ResourceManager resources({64U << 20, 16U << 20, 64U << 20, 1, 0});
    const ResourceManager insufficient({64U << 20, 10U << 20, 64U << 20, 1, 0});
    (void)prepareBasemap(cache, fixtureSource(original, full, "dense-grid-before"), 2, resources);
    const BasemapMeshStore before(cache);
    const auto source = fixtureSource(input, full, "dense-grid");
    auto attempts = 0;
    const auto observe = [&](const auto& update) {
        if (update.stage != Stage::reading || update.featuresRead) return;
        ++attempts;
        require(BasemapMeshStore(cache).identity(full) == before.identity(full),
                "An unfinished generation displaced a usable basemap");
    };
    rejects([&] { (void)prepareBasemap(cache, source, 2, insufficient, {}, observe); },
            "Basemap preparation exceeded the working-memory budget");
    require(attempts == 1 && !insufficient.snapshot().temporaryBytes,
            "Working-memory exhaustion retried the grid or retained a reservation");
    attempts = 0;
    const auto stats = prepareBasemap(cache, source, 2, resources, {}, observe);
    require(attempts == 2 && !stats.reused && stats.vertices >= 72'000,
            "Dense Full preparation did not retry with the finer grid");
    require(!preparedBasemapTemporaryBytes(cache) && !resources.snapshot().temporaryBytes &&
            stats.peakWorkingBytes <= resources.snapshot().budget.temporaryBytes,
            "Dense Full preparation retained a staged file or exceeded its working-memory budget");
    const BasemapMeshStore after(cache);
    requireQuarterDegreeGrid(after);
    const auto land = after.read(pageAt(after, full, 10.00011, 0.00011));
    require(hasLand(land, 10.00011, 0.00011) && !hasLand(land, 10.00014, 0.00014),
            "Dense clipping lost an island or filled its neighbouring water");
    require(prepareBasemap(cache, source, 2, resources).reused,
            "Warm preparation rebuilt a compatible quarter-degree mesh");
}

void checkLargeRecordGrid(const fs::path& path) {
    constexpr auto full = BasemapResolution::full;
    using Stage = BasemapPreparationProgress::Stage;
    const auto input = path / "large-record" / "basemap_full.shp";
    const auto cache = path / "cache-large-record";
    {
        const auto dataset = createShapefile(input);
        auto* layer = dataset->GetLayer(0);
        // Put the large record beyond the projection limit so the fixture
        // tests SHX selection without an expensive dense triangulation.
        OGRLinearRing ring;
        constexpr int count = 265'000;
        for (int i = 0; i < count; ++i) ring.addPoint(20 + 0.5 * i / count, 86.0);
        ring.addPoint(20.5, 86.5);
        ring.addPoint(20, 86.5);
        ring.closeRings();
        OGRPolygon polygon;
        require(polygon.addRing(&ring) == OGRERR_NONE, "Could not add large fixture ring");
        writePolygon(*layer, polygon);
        addPolygon(*layer, {{54, 2}, {56, 2}, {56, 4}, {54, 4}});
    }
    require(largestBasemapShapefileRecord(input, {}) > (4U << 20), "Fixture record is too small");
    const ResourceManager resources({192U << 20, 128U << 20, 64U << 20, 1, 0});
    auto attempts = 0;
    const auto stats = prepareBasemap(cache, fixtureSource(input, full, "large-record"), 2, resources, {},
        [&](const auto& update) { if (update.stage == Stage::reading && !update.featuresRead) ++attempts; });
    require(!stats.reused && stats.vertices && attempts == 1, "Large Full source was prepared more than once");
    const BasemapMeshStore store(cache);
    requireQuarterDegreeGrid(store);
    require(hasLand(store.read(pageAt(store, full, 55.1, 3.1)), 55.1, 3.1),
            "Large-record grid selection lost valid land");
}

void checkSourceSupersession(const fs::path& path, const ResourceManager& resources) {
    const auto original = path / "superseded" / "basemap_crude_10x10.shp";
    const auto replacement = path / "current" / "basemap_crude_10x10.shp";
    const auto cache = path / "cache-supersession";
    createFixture(original);
    createFixture(replacement, true);
    const auto old = importBasemapSources(cache, original.parent_path());
    require(old.size() == 1, "Fixture import did not create the expected source");
    (void)prepareBasemap(cache, old.front(), 2, resources);
    const auto current = importBasemapSources(cache, replacement.parent_path());
    require(current.size() == 1 && old.front().fingerprint != current.front().fingerprint,
            "Fixture import did not create distinct immutable sources");
    rejects([&] { (void)prepareBasemap(cache, old.front(), 2, resources); },
            "Old preparation was reported as reused after a newer source was installed");
    (void)prepareBasemap(cache, current.front(), 2, resources);
    rejects([&] { (void)prepareBasemap(cache, old.front(), 2, resources); },
            "Old preparation replaced a newer installed source");
    const BasemapMeshStore store(cache);
    require(store.sourceFingerprint(BasemapResolution::crude) == current.front().fingerprint,
            "The active mesh was rolled back to an old source");
}

void checkImportPolicyAndSeams(const fs::path& path, const ResourceManager& resources) {
    const auto input = path / "planar" / "basemap_crude_10x10.shp";
    const auto cache = path / "cache with ? and #% characters";
    constexpr auto crude = BasemapResolution::crude;
    createFixture(input);
    const auto planar = importBasemapSources(cache, input.parent_path());
    require(planar.size() == 1 && !planar.front().wrapAntimeridian, "Imported WGS 84 did not default to planar edges");
    (void)prepareBasemap(cache, planar.front(), 2, resources);
    {
        const BasemapMeshStore store(cache);
        const auto location = pageAt(store, crude, 1, 10.5);
        require(hasLand(store.read(location), 1, 10.5), "A broad planar rectangle was inverted west of Greenwich");
        require(!hasLand(store.read(pageAt(store, crude, 179, 10.5)), 179, 10.5),
                "A broad planar rectangle was incorrectly wrapped at the antimeridian");

        const auto expectRoundedCoverage = [&](Point point) {
            const Bounds required{point.x, point.y, point.x, point.y};
            const auto selected = store.pages(crude, required, 4);
            require(std::ranges::any_of(selected, [&](const auto& page) { return page.bounds.contains(required); }),
                    "A point between rounded and unrounded grid seams had no page");
        };
        expectRoundedCoverage({(mercator(30, 0).x + std::round(mercator(30, 0).x)) * 0.5, 1000});
        expectRoundedCoverage({1000, (mercator(0, 30).y + std::round(mercator(0, 30).y)) * 0.5});
    }
    modifyDatabase(preparedBasemapPath(cache, crude), "DROP TABLE geometry_options");
    require(!BasemapMeshStore(cache).available(crude), "A legacy imported mesh was mounted with its old policy");
    require(!prepareBasemap(cache, planar.front(), 2, resources).reused,
            "Warm preparation reused a legacy implicit-wrap import");

    const auto wrapped = importBasemapSources(cache, input.parent_path(), {}, nullptr, true);
    require(wrapped.size() == 1 && wrapped.front().wrapAntimeridian &&
            (wrapped.front().fingerprint != planar.front().fingerprint || wrapped.front().version != planar.front().version),
            "Antimeridian policy change did not change source identity");
    require(!prepareBasemap(cache, wrapped.front(), 2, resources).reused, "Changing import policy kept old geometry");
    const BasemapMeshStore store(cache);
    require(hasLand(store.read(pageAt(store, crude, -179.8, 35.1)), -179.8, 35.1),
            "An explicitly wrapped narrow crossing did not survive import");
    require(!hasLand(store.read(pageAt(store, crude, 1, 35.1)), 1, 35.1),
            "An explicitly wrapped narrow crossing painted across Greenwich");
}

void checkPartialIndexPressure(const fs::path& path, const ResourceManager& resources) {
    const auto input = path / "pressure" / "basemap_full.shp";
    const auto cache = path / "cache-pressured";
    constexpr auto crude = BasemapResolution::crude;
    constexpr auto full = BasemapResolution::full;
    createFixture(input, true);
    (void)prepareBasemap(cache, fixtureSource(input, crude, "crude-pressure"), 2, resources);
    (void)prepareBasemap(cache, fixtureSource(input, full, "full-pressure"), 2, resources);
    const ResourceManager limited({2U << 20, 512U << 10, 32U << 20, 1, 0});
    auto transient = limited.tryReserve(ResourceKind::decodedBasemap, 512U << 10);
    require(transient.has_value(), "Could not simulate transient resource pressure");
    const BasemapMeshStore partial(cache, &limited);
    require(partial.available(crude) && !partial.available(full) && partial.resourceLimited(),
            "Finer index pressure discarded an admitted coarse level");
    transient.reset();
    const BasemapMeshStore recovered(cache, &limited, &partial);
    require(recovered.available(crude) && recovered.available(full) && !recovered.resourceLimited() &&
            partial.identity(crude) == recovered.identity(crude),
            "Discovery could not reuse the held coarse index and admit the fine level after pressure cleared");
}

void runTests() {
    Directory temporary;
    const auto input = temporary.path / "input" / "basemap_full.shp";
    const auto replacement = temporary.path / "replacement" / "basemap_full.shp";
    const auto bad = temporary.path / "invalid" / "basemap_full.shp";
    createFixture(input);
    createFixture(replacement, true);
    createFixture(bad, true, 3857);

    const ResourceManager resources({128U << 20, 64U << 20, 64U << 20, 1, 0});
    const auto cache = temporary.path / "cache";
    const auto source = fixtureSource(input, BasemapResolution::full, "first-fixture", true);
    using Stage = BasemapPreparationProgress::Stage;
    std::vector<BasemapPreparationProgress> progress;
    const auto observe = [&](const auto& update) { progress.push_back(update); };
    const auto cold = prepareBasemap(cache, source, 2, resources, {}, observe);
    require(!cold.reused && cold.pages > 100 && cold.preparedBytes, "Cold preparation did not publish a mesh");
    require(progress.size() >= 3 && progress.front().stage == Stage::reading &&
            progress.front().featuresRead == 0 && progress.front().totalFeatures == 8 &&
            progress[progress.size() - 2].stage == Stage::finishing &&
            progress.back().stage == Stage::publishing && progress.back().featuresRead == 8,
            "Preparation did not report source and publication progress");
    const BasemapMeshStore first(cache);
    require(first.available(BasemapResolution::full) && !first.available(BasemapResolution::high),
            "A missing level was incorrectly considered available");
    require(first.sourceFingerprint(BasemapResolution::full) == "first-fixture", "Source fingerprint lost");
    checkGeometry(first, resources);

    auto unavailableSource = source;
    unavailableSource.shapefile = temporary.path / "missing.shp";
    progress.clear();
    const auto warm = prepareBasemap(cache, unavailableSource, 2, resources, {}, observe);
    require(warm.reused && warm.vertices == cold.vertices, "Warm preparation reopened source geometry");
    require(progress.empty(), "Warm preparation reported unnecessary source or publication work");

    const auto badSource = fixtureSource(bad, BasemapResolution::full, "invalid-crs");
    rejects([&] { (void)prepareBasemap(cache, badSource, 2, resources); }, "Wrong CRS was accepted");
    const auto newer = fixtureSource(replacement, BasemapResolution::full, "second-fixture");
    std::stop_source stopped;
    stopped.request_stop();
    rejects([&] { (void)prepareBasemap(cache, newer, 2, resources, stopped.get_token()); },
            "Cancelled preparation was accepted");
    std::stop_source duringPublication;
    rejects([&] {
        (void)prepareBasemap(cache, newer, 2, resources, duringPublication.get_token(), [&](const auto& update) {
            if (update.stage == Stage::publishing) duringPublication.request_stop();
        });
    }, "Cancellation at publication was ignored");
    {
        const BasemapMeshStore stillFirst(cache);
        require(first.identity(BasemapResolution::full) == stillFirst.identity(BasemapResolution::full),
                "Failed or cancelled preparation replaced an active generation");
    }

    const auto rebuilt = prepareBasemap(cache, newer, 2, resources);
    require(!rebuilt.reused, "New sources did not lead to a new prepared mesh");
    const BasemapMeshStore second(cache);
    constexpr auto full = BasemapResolution::full;
    require(first.identity(full) != second.identity(full), "Atomic replacement reused the old generation identity");
    require(hasLand(first.read(pageAt(first, full, 5.1, 1.1), &resources), 5.1, 1.1),
            "A live reader lost its immutable generation after replacement");
    require(!hasLand(second.read(pageAt(second, full, 5.1, 1.1), &resources), 5.1, 1.1),
            "A new reader saw the replaced generation");
    require(hasLand(second.read(pageAt(second, full, 55.1, 3.1), &resources), 55.1, 3.1),
            "The replacement generation geometry is missing");
    const auto secondPage = pageAt(second, full, 55.1, 3.1);
    rejects([&] { (void)second.read(secondPage, &resources, stopped.get_token()); },
            "Cancelled basemap read unexpectedly succeeded");
    const ResourceManager limited({16U << 20, 16U << 20, 1, 1, 0});
    rejects([&] { (void)second.read(secondPage, &limited); }, "Decoded basemap did not respect its CPU budget");
    require(limited.snapshot().cpuBytes == 0, "Failed basemap read retained working memory");

    modifyDatabase(preparedBasemapPath(cache, full), "UPDATE frames SET payload=zeroblob(length(payload))");
    const BasemapMeshStore corrupted(cache);
    rejects([&] { (void)corrupted.read(pageAt(corrupted, full, 55.1, 3.1)); }, "Corrupt mesh frame was decoded");
    require(!BasemapMeshStore(cache).available(full), "A generation with a corrupt frame was remounted");
    require(!prepareBasemap(cache, newer, 2, resources).reused, "Preparation reused a damaged generation");
    require(BasemapMeshStore(cache).available(full), "Rebuilt mesh remained damaged");
    modifyDatabase(preparedBasemapPath(cache, full), "DELETE FROM pages");
    const BasemapMeshStore orphanFrames(cache);
    rejects([&] { (void)orphanFrames.read(pageAt(orphanFrames, full, 55.1, 3.1)); },
            "A land page with orphan frames was rendered as open ocean");
    require(!BasemapMeshStore(cache).available(full), "Orphan frame damage went unmarked");
    checkSubdivision(temporary.path, resources);
    checkDenseGridFallback(temporary.path);
    checkLargeRecordGrid(temporary.path);
    checkSourceSupersession(temporary.path, resources);
    checkImportPolicyAndSeams(temporary.path, resources);
    checkPartialIndexPressure(temporary.path, resources);
}

} // namespace

int main(int argc, char** argv) {
    try {
        if (argc == 3 && std::string_view(argv[1]) == "--pack-reference") {
            Directory temporary;
            const auto input = temporary.path / "basemap_full.shp";
            createFixture(input);
            const ResourceManager resources({128U << 20, 64U << 20, 64U << 20, 1, 0});
            for (unsigned i = 0; i < 5; ++i) {
                auto source = fixtureSource(input, static_cast<BasemapResolution>(i), "synthetic", true);
                (void)prepareBasemap(argv[2], source, 2, resources);
            }
        } else if (argc == 3 && std::string_view(argv[1]) == "--write-fixture") {
            createFixture(fs::path(argv[2]) / "basemap_crude_10x10.shp");
        } else {
            runTests();
        }
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
