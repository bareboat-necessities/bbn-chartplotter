/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "charts/chart_plan.hpp"
#include "charts/charts.hpp"
#include "charts/inventory_store.hpp"
#include "enc/catalogue_mark_spool.hpp"
#include "enc/enc.hpp"
#include "enc/feature_model.hpp"
#include "enc/feature_model_codec.hpp"
#include "portrayal/enc.hpp"
#include "scheduler/resource_manager.hpp"
#include "scheduler/worker_pool.hpp"
#include "terrain/enc_features.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <initializer_list>
#include <iostream>
#include <limits>
#include <memory>
#include <numeric>
#include <set>
#include <stdexcept>
#include <thread>
#include <tuple>
#include <utility>
#include <vector>

#include <gdal_priv.h>
#include <ogrsf_frmts.h>
#include <sys/resource.h>

namespace {

using Dataset = std::unique_ptr<GDALDataset, decltype(&GDALClose)>;
using Feature = std::unique_ptr<OGRFeature, decltype(&OGRFeature::DestroyFeature)>;
using Transform = std::unique_ptr<OGRCoordinateTransformation, decltype(&OCTDestroyCoordinateTransformation)>;
using NumericFields = std::initializer_list<std::pair<const char*, double>>;
using StringListFields = std::initializer_list<std::pair<const char*, const char* const*>>;

void require(bool result, const char* message) {
    if (!result) {
        throw std::runtime_error(message);
    }
}

OGRLayer& createLayer(GDALDataset& dataset, OGRSpatialReference& srs, const char* name,
                      OGRwkbGeometryType type,
                      std::initializer_list<std::pair<const char*, OGRFieldType>> fields) {
    auto* layer = dataset.CreateLayer(name, &srs, type);
    require(layer != nullptr, "Cannot create fixture layer");
    for (const auto& [fieldName, fieldType] : fields) {
        OGRFieldDefn field(fieldName, fieldType);
        require(layer->CreateField(&field) == OGRERR_NONE, "Cannot create fixture field");
    }
    return *layer;
}

void addFeature(OGRLayer& layer, const OGRGeometry* geometry, NumericFields fields,
                const char* quality = nullptr) {
    Feature feature(OGRFeature::CreateFeature(layer.GetLayerDefn()), &OGRFeature::DestroyFeature);
    if (geometry) {
        require(feature->SetGeometry(geometry) == OGRERR_NONE, "Cannot set fixture geometry");
    }
    for (const auto& [name, value] : fields) {
        feature->SetField(name, value);
    }
    if (quality) {
        const char* const codes[]{quality, nullptr};
        feature->SetField("QUASOU", codes);
    }
    require(layer.CreateFeature(feature.get()) == OGRERR_NONE, "Cannot write fixture feature");
}

void addPoint(OGRLayer& layer, double x, double north, NumericFields fields,
              const char* quality = nullptr) {
    const OGRPoint point(x, north);
    addFeature(layer, &point, fields, quality);
}

void writeS57Feature(GDALDataset& dataset, const char* name, const OGRGeometry* geometry,
                     NumericFields fields, int edgeId = 0, StringListFields lists = {}) {
    auto* layer = dataset.GetLayerByName(name);
    require(layer != nullptr, "No S-57 fixture layer");
    Feature feature(OGRFeature::CreateFeature(layer->GetLayerDefn()), &OGRFeature::DestroyFeature);
    for (const auto& [field, value] : fields) feature->SetField(field, value);
    for (const auto& [field, value] : lists) feature->SetField(field, value);
    if (geometry) require(feature->SetGeometry(geometry) == OGRERR_NONE, "Cannot set S-57 fixture geometry");
    if (edgeId) {
        for (const auto& [field, value] : std::initializer_list<std::pair<const char*, int>>{
            {"NAME_RCNM", 130}, {"NAME_RCID", edgeId}, {"ORNT", 1}, {"USAG", 1}, {"MASK", 2},
        }) {
            feature->SetField(field, 1, &value);
        }
    }
    require(layer->CreateFeature(feature.get()) == OGRERR_NONE, "Cannot write S-57 fixture record");
}

void writeS57Node(GDALDataset& dataset, int id, const OGRPoint& point) {
    writeS57Feature(dataset, "ConnectedNode", &point, {{"RCNM", 120}, {"RCID", id}, {"RVER", 1}, {"RUIN", 1}});
}

void writeS57Edge(GDALDataset& dataset, int id, int firstNode, int lastNode, const OGRLineString& edge) {
    writeS57Feature(dataset, "Edge", &edge, {
        {"RCNM", 130}, {"RCID", id}, {"RVER", 1}, {"RUIN", 1},
        {"NAME_RCNM_0", 120}, {"NAME_RCID_0", firstNode}, {"ORNT_0", 255}, {"USAG_0", 255},
        {"TOPI_0", 1}, {"MASK_0", 255}, {"NAME_RCNM_1", 120}, {"NAME_RCID_1", lastNode},
        {"ORNT_1", 255}, {"USAG_1", 255}, {"TOPI_1", 2}, {"MASK_1", 255},
    });
}

void testGeometryScale() {
    struct TempCell {
        const std::filesystem::path path = std::string(CPLGenerateTempFilename("feature-scale")) + ".000";
        ~TempCell() { VSIUnlink(path.c_str()); }
    } cell;
    constexpr int denominator = 23'000;
    {
        auto* driver = GetGDALDriverManager()->GetDriverByName("S57");
        require(driver != nullptr, "GDAL S-57 driver unavailable");
        const char* options[]{"S57_CSCL=14000", nullptr};
        const Dataset dataset(driver->Create(cell.path.c_str(), 0, 0, 0, GDT_Unknown, options), &GDALClose);
        require(dataset != nullptr, "Cannot create S-57 scale cell");
        writeS57Node(*dataset, 1, OGRPoint(0.0, 0.0));
        writeS57Node(*dataset, 2, OGRPoint(0.02, 0.0));
        OGRLineString edge;
        edge.addPoint(0.01, 0.005);
        writeS57Edge(*dataset, 1, 1, 2, edge);
        edge.empty();
        edge.addPoint(0.02, 0.0);
        edge.addPoint(0.02, 0.02);
        edge.addPoint(0.0, 0.02);
        writeS57Edge(*dataset, 2, 1, 1, edge);
        writeS57Feature(*dataset, "DEPCNT", nullptr,
            {{"RCID", 1}, {"PRIM", 2}, {"GRUP", 2}, {"OBJL", 43}, {"RVER", 1},
             {"FIDN", 1}, {"FIDS", 1}, {"AGEN", 540}, {"VALDCO", 10}, {"SCAMIN", denominator}}, 1);
        writeS57Feature(*dataset, "BUAARE", nullptr,
            {{"RCID", 2}, {"PRIM", 3}, {"GRUP", 2}, {"OBJL", 13}, {"RVER", 1},
             {"FIDN", 2}, {"FIDS", 1}, {"AGEN", 540}, {"SCAMIN", denominator}}, 2);
        const char* const qualifiers[]{"1", "", "4", nullptr};
        const char* const surfaces[]{"4", "1", "17", nullptr};
        writeS57Feature(*dataset, "SBDARE", nullptr,
            {{"RCID", 3}, {"PRIM", 3}, {"GRUP", 2}, {"OBJL", 121}, {"RVER", 1},
             {"FIDN", 3}, {"FIDS", 1}, {"AGEN", 540}, {"SCAMIN", denominator}}, 2,
            {{"NATQUA", qualifiers}, {"NATSUR", surfaces}});
        writeS57Feature(*dataset, "LNDARE", nullptr,
            {{"RCID", 4}, {"PRIM", 3}, {"GRUP", 2}, {"OBJL", 71}, {"RVER", 1},
             {"FIDN", 4}, {"FIDS", 1}, {"AGEN", 540}, {"SCAMIN", denominator}}, 2);
    }

    const auto model = chart::readChartDataset(cell.path);
    const auto paged = chart::spoolS57ChartDataset(cell.path, std::filesystem::absolute(cell.path).parent_path(),
                                                  40 * 1024);
    require(paged.metadata.cell == model.metadata.cell && paged.metadata.edition == model.metadata.edition &&
            paged.metadata.update == model.metadata.update &&
            paged.metadata.compilationScale == model.metadata.compilationScale,
            "Bounded S-57 preparation changed the dataset metadata");
    for (int pass = 0; pass < 2; ++pass) {
        std::size_t next = 0;
        paged.replay([&](const chart::ChartFeature& actual) {
            const auto& expected = model.features.at(next++);
            const auto linkKey = [](const chart::FeatureLink& link) {
                return std::tie(link.kind, link.targetLayer, link.targetId, link.association, link.role);
            };
            require(actual.kind == expected.kind && actual.sourceId == expected.sourceId &&
                    actual.sourceType == expected.sourceType && actual.type == expected.type &&
                    actual.conversion == expected.conversion && actual.geometry == expected.geometry &&
                    chart::feature_model_codec::encode(actual) == chart::feature_model_codec::encode(expected) &&
                    std::ranges::equal(actual.links, expected.links, {}, linkKey, linkKey),
                    "Bounded S-57 preparation changed a source record or its ordinal");
        });
        require(next == model.features.size(), "Bounded S-57 preparation changed the record count");
    }
    chart::ResourceManager inventoryBudget({.temporaryBytes = 3 * 1024 * 1024});
    const std::array inputs{cell.path};
    const auto inventory = chart::discoverLocalChartInventory(inputs, {}, {}, &inventoryBudget);
    require(inventory.errors.empty() && inventory.cells.size() == 1 &&
            inventory.cells.front().cell == model.metadata.cell && !inventory.cells.front().coverage.empty(),
            "Bounded local discovery must recover the feature extent when the cell has no coverage features");
    const auto seabed = std::ranges::find(model.features, "SBDARE", &chart::ChartFeature::sourceType);
    require(seabed != model.features.end(), "S-57 seabed feature did not reach the feature model");
    const auto* sourceQualifiers = chart::featureAttribute(seabed->sourceAttributes, "NATQUA");
    const auto* qualifiers = chart::featureAttribute(seabed->attributes, "natureOfSurfaceQualifyingTerms");
    const auto* surfaces = chart::featureAttribute(seabed->attributes, "natureOfSurface");
    require(sourceQualifiers && *sourceQualifiers == chart::AttributeValue(std::string("1,,4")) &&
            qualifiers && *qualifiers == *sourceQualifiers &&
            surfaces && *surfaces == chart::AttributeValue(std::vector<std::int64_t>{4, 1, 17}),
            "S-57 ingestion shifted the positional seabed qualifiers used for fS M bkSh");

    const auto scene = chart::read_enc(cell.path, nullptr, nullptr, {});
    for (const auto* vertices : {&scene.lines, &scene.triangles}) {
        require(!vertices->empty() && std::ranges::all_of(*vertices, [](const auto& vertex) {
            return vertex.max_scale == denominator;
        }), "S-57 general geometry lost its feature scale denominator");
    }
    const auto firstStructure = std::ranges::find(scene.triangles, chart::rgba(141, 100, 46), &chart::ChartVertex::color);
    require(firstStructure != scene.triangles.begin() && firstStructure != scene.triangles.end() &&
            std::ranges::all_of(scene.triangles.begin(), firstStructure, [](const auto& vertex) {
                return vertex.color == chart::rgba(191, 190, 143);
            }) && std::ranges::none_of(firstStructure, scene.triangles.end(), [](const auto& vertex) {
                return vertex.color == chart::rgba(191, 190, 143);
            }), "Land and structure triangles changed paint order");

    const auto chart_data = chart::compileEnc(cell.path);
    const auto tiles = chart::chartTiles(chart_data);
    const std::array<const chart::ChartTiles*, 1> active{&tiles};
    std::size_t scale_rejections{};
    std::size_t visible{};
    const auto view = chart::View{chart_data.bounds.center(), denominator * (0.0254 / 96.0) * 1.1};
    chart::forEachVisibleTile(active, chart::ViewFootprint(view, {1000, 1000}),
        [&](std::size_t, const chart::Tile& tile, double) { visible += tile.order != chart::coverageTileOrder; },
        &scale_rejections);
    require(visible == 0 && scale_rejections > 0, "General geometry remained visible beyond its SCAMIN");

    const auto root = std::filesystem::absolute(cell.path.string() + ".cache");
    struct TempCache {
        const std::filesystem::path path;
        ~TempCache() {
            std::error_code ignored;
            std::filesystem::remove_all(path, ignored);
        }
    } cache{root};
    const auto workspace = root / "streamed-portrayal";
    std::filesystem::create_directories(workspace);
    const auto records = chart::spoolChartDataset(cell.path, workspace);
    std::vector<chart::ChartVertex> streamedTriangles;
    std::vector<chart::ChartVertex> streamedLines;
    const auto streamed = chart::read_enc_streamed(cell.path, nullptr, nullptr, {}, records, workspace,
        {
            .triangles = [&](std::span<const chart::ChartVertex> batch) {
                streamedTriangles.insert(streamedTriangles.end(), batch.begin(), batch.end());
            },
            .lines = [&](std::span<const chart::ChartVertex> batch) {
                streamedLines.insert(streamedLines.end(), batch.begin(), batch.end());
            },
            .point = [](chart::EncPoint) {},
            .sounding = [](chart::Sounding) {},
        });
    const auto vertexFields = [](const chart::ChartVertex& vertex) {
        return std::tuple(vertex.x, vertex.y, vertex.color, vertex.layer, vertex.max_scale);
    };
    require(streamed.origin == scene.origin && streamed.compilation_scale == scene.compilation_scale &&
            streamed.triangles.empty() && streamed.lines.empty() &&
            std::ranges::equal(streamedTriangles, scene.triangles, {}, vertexFields, vertexFields) &&
            std::ranges::equal(streamedLines, scene.lines, {}, vertexFields, vertexFields),
            "Streaming ENC portrayal changed the source paint order or scale");
    std::filesystem::create_directories(root / "storage");
    std::filesystem::create_directory_symlink("storage", root / "cache-link");
    chart::ChartSources sources;
    sources.cacheDirectory = (root / "cache-link").lexically_relative(std::filesystem::current_path());
    sources.localInputs.push_back(cell.path);
    sources.offline = true;
    chart::WorkerPool workers(1);
    std::size_t charts{};
    chart::streamCharts(sources, [&](chart::Chart) { ++charts; }, {}, {}, &workers);
    require(charts == 1, "A symlinked cache root prevented chart publication");
    const auto prepared = std::ranges::count_if(
        std::filesystem::recursive_directory_iterator(root / "storage" / "dataset-generations"),
        [](const auto& entry) { return entry.path().extension() == ".mesh" && entry.path().parent_path().filename() == "basic"; });
    require(prepared == 1, "The relative cache root lost the published portrayal configuration");

    sources.meshRequest.residentLimit = 1;
    std::string limitReason;
    sources.resourceLimited = [&](std::string_view source, std::string_view reason) {
        if (std::filesystem::equivalent(std::filesystem::path(source), cell.path)) limitReason = reason;
    };
    bool limited = false;
    try {
        chart::streamCharts(sources, [&](chart::Chart) { ++charts; }, {}, {}, &workers);
    } catch (const std::runtime_error&) {
        limited = true;
    }
    require(limited && charts == 1 && limitReason.find("residency budget") != std::string::npos,
            "A cached chart over budget must report resource-limited coverage");
    sources.meshRequest = {};
    chart::streamCharts(sources, [&](chart::Chart) { ++charts; }, {}, {}, &workers);
    require(charts == 2, "Raising available residency must allow the same cached chart to load");
}

constexpr std::size_t MiB = 1024 * 1024;
constexpr int contoursPerZone = 32;
constexpr int interiorPoints = 96;
constexpr double zoneSpacing = 0.08;

void writeLargeS57Cell(const std::filesystem::path& path, int zonesPerSide) {
    auto* driver = GetGDALDriverManager()->GetDriverByName("S57");
    require(driver != nullptr, "GDAL S-57 driver unavailable");
    const char* const options[]{"S57_CSCL=14000", nullptr};
    const Dataset dataset(driver->Create(path.c_str(), 0, 0, 0, GDT_Unknown, options), &GDALClose);
    require(dataset != nullptr, "Cannot create oversized S-57 fixture");
    int record = 0;
    for (int row = 0; row < zonesPerSide; ++row) {
        for (int column = 0; column < zonesPerSide; ++column) {
            const double west = 1.0 + column * zoneSpacing;
            for (int contour = 0; contour < contoursPerZone; ++contour) {
                const double latitude = 1.0 + row * zoneSpacing + contour * 0.00018;
                const int id = ++record;
                const int start = id * 2 - 1;
                const int end = id * 2;
                writeS57Node(*dataset, start, OGRPoint(west, latitude));
                writeS57Node(*dataset, end, OGRPoint(west + 0.01, latitude));
                OGRLineString edge;
                for (int point = 1; point <= interiorPoints; ++point) {
                    edge.addPoint(west + 0.01 * point / (interiorPoints + 1),
                                  latitude + 0.00004 * (point % 2));
                }
                writeS57Edge(*dataset, id, start, end, edge);
                writeS57Feature(*dataset, "DEPCNT", nullptr,
                    {{"RCID", id}, {"PRIM", 2}, {"GRUP", 2}, {"OBJL", 43}, {"RVER", 1},
                     {"FIDN", id}, {"FIDS", 1}, {"AGEN", 540}, {"VALDCO", 7}}, id);
            }
        }
    }
}

chart::Bounds zoneBounds(int row, int column) {
    const double west = 1.0 + column * zoneSpacing;
    const double south = 1.0 + row * zoneSpacing;
    const auto lower = chart::mercator(west - 0.001, south - 0.001);
    const auto upper = chart::mercator(west + 0.011, south + 0.007);
    return {lower.x, lower.y, upper.x, upper.y};
}

void testCoincidentMotifBatches(const std::filesystem::path& scratch) {
    chart::CatalogueMarkSpool marks(scratch, {});
    constexpr std::size_t motifCount = 512;
    const auto appendLight = [&](const char* name) {
        marks.append(chart::EncPoint{12, 34, "LIGHTS", {{"OBJNAM", name}}});
    };
    appendLight("One");
    for (std::size_t i = 0; i < motifCount; ++i) {
        if (i == motifCount / 2) appendLight("Two");
        auto motif = chart::EncPoint{12, 34, "NEWOBJ", {}, chart::EncMotif{"RCKLDG01P", 4, 0, {}}};
        motif.source_record = static_cast<std::uint32_t>(i + 1);
        marks.append(std::move(motif));
    }
    appendLight("Three");

    std::vector<std::uint64_t> motifOrder;
    std::size_t totalLights = 0;
    marks.forEachBatch(14'000, false, [&](chart::EncScene& batch) {
        require(batch.points.size() < motifCount, "Coincident fill motifs must be split into bounded batches");
        std::size_t lights = 0;
        for (const auto& point : batch.points) {
            if (point.motif) {
                require(point.motif->glyph == "RCKLDG01P", "Cold motif staging lost its symbol");
                require(point.source_record == motifOrder.size() + 1,
                        "Cold motif staging lost the originating ENC record");
                motifOrder.push_back(point.sourceOrder);
            } else {
                require(point.acronym == "LIGHTS", "Cold motif staging changed a coincident mark");
                ++lights;
            }
        }
        require(lights == 0 || lights == 3, "Coincident ordinary marks must share one portrayal batch");
        totalLights += lights;
    }, {});
    require(motifOrder.size() == motifCount && std::ranges::is_sorted(motifOrder) &&
                std::adjacent_find(motifOrder.begin(), motifOrder.end()) == motifOrder.end() && totalLights == 3,
            "Cold motif staging changed pick order or dropped a coincident mark");
}

void testColdPreparation(int zonesPerSide, bool benchmark = false) {
    struct Scratch {
        const std::filesystem::path path = [] {
            auto name = (std::filesystem::temp_directory_path() / "cold-enc-XXXXXX").string();
            require(mkdtemp(name.data()) != nullptr, "Cannot create cold ENC fixture directory");
            return std::filesystem::path(name);
        }();
        ~Scratch() {
            std::error_code ignored;
            std::filesystem::remove_all(path, ignored);
        }
    } scratch;
    const auto input = scratch.path / "TESTCOLD.000";
    writeLargeS57Cell(input, zonesPerSide);
    const auto size = std::filesystem::file_size(input);
    constexpr std::size_t temporaryLimit = 8 * MiB;
    constexpr std::size_t pageLimit = 2 * MiB;
    require(4 * MiB + 6 * size > temporaryLimit, "Cold ENC fixture must exceed the old admission estimate");

    chart::ChartSources sources;
    sources.cacheDirectory = scratch.path / "prepared";
    sources.localInputs.push_back(input);
    sources.offline = true;
    sources.meshRequest.residentLimit = pageLimit;
    sources.resources = std::make_shared<chart::ResourceManager>(
        chart::ResourceBudgets{.cpuBytes = 24 * MiB, .temporaryBytes = temporaryLimit});
    chart::WorkerPool workers(1, sources.resources);
    auto page = [&](chart::Bounds view) {
        sources.meshRequest.viewport = chart::ChartPageRequest{view, view};
        std::optional<chart::Chart> loaded;
        chart::streamCharts(sources, [&](chart::Chart chart) { loaded.emplace(std::move(chart)); }, {}, {}, &workers);
        require(loaded && loaded->meshPage && !loaded->tiles.empty(),
                "Oversized ENC preparation must return its requested page");
        require(chart::residentBytes(*loaded) < pageLimit, "Oversized ENC page exceeds its residency budget");
        require(chart::chartMeshCovers(loaded->bounds, loaded->meshPage, view),
                "Oversized ENC page does not cover its requested viewport");
        return std::move(*loaded);
    };
    const auto started = std::chrono::steady_clock::now();
    const auto first = page(zoneBounds(0, 0));
    const auto elapsed = std::chrono::duration<double>(std::chrono::steady_clock::now() - started);
    const auto usage = sources.resources->snapshot();
    const auto vertices = [](const chart::Chart& loaded) {
        return std::accumulate(loaded.tiles.begin(), loaded.tiles.end(), std::size_t{},
            [](std::size_t total, const chart::Tile& tile) { return total + tile.vertices.size(); });
    };
    // The source has two endpoint nodes and the interior coordinates per line.
    constexpr auto regionVertices = 6 * contoursPerZone * (interiorPoints + 1);
    require(vertices(first) == regionVertices, "First cold page lost contour segments");
    require(usage.peakTemporaryBytes > 0 && usage.peakTemporaryBytes <= temporaryLimit &&
                usage.bytes[static_cast<std::size_t>(chart::ResourceKind::preparation)] == 0,
            "Cold ENC preparation must release its working reservation and stay within budget");
    if (benchmark) {
        struct rusage memory{};
        require(getrusage(RUSAGE_SELF, &memory) == 0, "Cannot read cold ENC process memory");
        std::cout << "zones=" << zonesPerSide * zonesPerSide << " source_bytes=" << size
                  << " complete_vertices=" << regionVertices * zonesPerSide * zonesPerSide
                  << " page_vertices=" << vertices(first) << " page_bytes=" << chart::residentBytes(first)
                  << " peak_temporary_bytes=" << usage.peakTemporaryBytes << " peak_rss_kib=" << memory.ru_maxrss
                  << " elapsed_s=" << elapsed.count() << '\n';
        return;
    }
    const auto second = page(zoneBounds(zonesPerSide - 1, zonesPerSide - 1));
    require(vertices(second) == regionVertices && first.bounds == second.bounds &&
                first.encSource.fingerprint == second.encSource.fingerprint && first.meshPage != second.meshPage,
            "Cold preparation must preserve distant geometry in the published mesh");
    const auto original = chart::readChartDataset(input);
    const auto checkPicks = [&](const chart::Chart& page, chart::Bounds view) {
        std::set<std::uint32_t> picked;
        std::size_t attributedVertices = 0;
        for (const auto& tile : page.tiles) {
            for (const auto& range : tile.featureRanges) {
                require(range.record > 0 && range.record <= original.features.size(),
                        "Streamed geometry used an invalid record number");
                const auto& feature = original.features[range.record - 1];
                require(feature.kind == chart::RecordKind::feature && feature.sourceType == "DEPCNT" && feature.bounds,
                        "Streamed picking must count spatial records in source order");
                const auto& extent = *feature.bounds;
                const auto lower = chart::mercator(extent.minX, extent.minY);
                const auto upper = chart::mercator(extent.maxX, extent.maxY);
                require(view.contains({lower.x, lower.y, upper.x, upper.y}),
                        "Streamed mesh attributed the viewport to a different contour");
                attributedVertices += range.vertexCount;
                picked.insert(range.record);
            }
        }
        require(picked.size() == contoursPerZone && attributedVertices == regionVertices,
                "A cold or reopened page lost pick attribution");
    };
    checkPicks(first, zoneBounds(0, 0));
    checkPicks(second, zoneBounds(zonesPerSide - 1, zonesPerSide - 1));

    // The headless prepare-only operation has no viewport from which to page.
    // Give it an empty cache so it must compile every tile with the same limit.
    sources.cacheDirectory = scratch.path / "prepare-only";
    sources.meshRequest = {.residentLimit = pageLimit, .metadataOnly = true};
    std::optional<chart::Chart> summary;
    chart::streamCharts(sources, [&](chart::Chart chart) { summary.emplace(std::move(chart)); }, {}, {}, &workers);
    require(summary && summary->tiles.empty() && summary->geometryCounts && summary->geometryCounts->tiles > 0 &&
                summary->geometryCounts->triangles ==
                    static_cast<std::size_t>(regionVertices / 3 * zonesPerSide * zonesPerSide) &&
                summary->bounds == first.bounds && summary->encSource.fingerprint == first.encSource.fingerprint,
            "Cold prepare-only must report the complete mesh without decoding its tiles");

    sources.cacheDirectory = scratch.path / "cancelled";
    auto occupy = sources.resources->tryReserve(chart::ResourceKind::preparation, temporaryLimit);
    require(occupy.has_value(), "Cannot stage cold ENC cancellation fixture");
    std::stop_source cancellation;
    bool blocked = false;
    std::jthread watch([&](std::stop_token stop) {
        while (!stop.stop_requested()) {
            if (sources.resources->snapshot().pending != 0) {
                blocked = true;
                cancellation.request_stop();
                return;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    });
    bool returnedChart = false;
    chart::streamCharts(sources, [&](chart::Chart) { returnedChart = true; }, {}, cancellation.get_token(), &workers);
    watch.request_stop();
    watch.join();
    require(blocked && !returnedChart, "Cancelling a queued cold ENC must prevent chart publication");
    chart::InventoryStore inventory(sources.cacheDirectory / "chart-inventory.sqlite");
    require(!inventory.generationProtected(first.encSource.fingerprint),
            "Cancelling a cold ENC must leave its generation unpublished");
    require(std::ranges::none_of(
                std::filesystem::recursive_directory_iterator(sources.cacheDirectory),
                [](const auto& entry) { return entry.path().extension() == ".mesh"; }),
            "Cancelling a cold ENC must leave no published mesh");
    testCoincidentMotifBatches(scratch.path);
}

void populate(GDALDataset& dataset, OGRSpatialReference& srs) {
    auto& dsid = createLayer(dataset, srs, "DSID", wkbNone,
                            {{"DSPM_VDAT", OFTInteger}, {"DSPM_SDAT", OFTInteger}});
    addFeature(dsid, nullptr, {{"DSPM_VDAT", 16.0}, {"DSPM_SDAT", 12.0}});

    auto& regional = createLayer(dataset, srs, "M_VDAT", wkbPolygon, {{"VERDAT", OFTInteger}});
    OGRLinearRing ring;
    ring.addPoint(1740.0, 100.0);
    ring.addPoint(1760.0, 100.0);
    ring.addPoint(1760.0, 120.0);
    ring.addPoint(1740.0, 120.0);
    ring.closeRings();
    OGRPolygon polygon;
    require(polygon.addRing(&ring) == OGRERR_NONE, "Cannot build fixture polygon");
    addFeature(regional, &polygon, {{"VERDAT", 3.0}});

    auto& wrecks = createLayer(dataset, srs, "WRECKS", wkbPoint,
                              {{"VALSOU", OFTReal}, {"QUASOU", OFTStringList}});
    addPoint(wrecks, 1000.0, 200.0, {{"VALSOU", 5.75}});
    addPoint(wrecks, 1100.0, 200.0, {{"VALSOU", -2.25}});
    addPoint(wrecks, 1200.0, 200.0, {{"VALSOU", 30.0}}, "2");
    addPoint(wrecks, 1300.0, 200.0, {{"VALSOU", 31.0}}, "5");
    addPoint(wrecks, 1400.0, 200.0, {{"VALSOU", 32.0}}, "6");
    addPoint(wrecks, 1500.0, 200.0, {{"VALSOU", 33.0}}, "7");
    addPoint(wrecks, 1600.0, 200.0, {});
    addPoint(wrecks, 2100.0, 200.0, {{"VALSOU", 34.0}}, "3");
    addPoint(wrecks, 2200.0, 200.0, {{"VALSOU", 35.0}}, "4");
    addPoint(wrecks, 2300.0, 200.0, {{"VALSOU", 36.0}}, "8");
    addPoint(wrecks, 2400.0, 200.0, {{"VALSOU", 37.0}}, "9");

    auto& rocks = createLayer(dataset, srs, "UWTROC", wkbPoint,
                              {{"VALSOU", OFTReal}, {"WATLEV", OFTInteger}});
    addPoint(rocks, 1700.0, 200.0, {{"VALSOU", -1.75}, {"WATLEV", 4.0}});
    addPoint(rocks, 1800.0, 200.0, {{"WATLEV", 3.0}});

    auto& obstructions = createLayer(dataset, srs, "OBSTRN", wkbUnknown,
                                     {{"VALSOU", OFTReal}, {"WATLEV", OFTInteger}});
    addPoint(obstructions, 1900.0, 200.0, {{"VALSOU", 1.25}});
    OGRLinearRing hazardRing;
    hazardRing.addPoint(1980.0, 180.0);
    hazardRing.addPoint(2020.0, 180.0);
    hazardRing.addPoint(2020.0, 220.0);
    hazardRing.addPoint(1980.0, 220.0);
    hazardRing.closeRings();
    OGRPolygon hazardArea;
    require(hazardArea.addRing(&hazardRing) == OGRERR_NONE, "Cannot build obstruction area");
    addFeature(obstructions, &hazardArea, {{"WATLEV", 3.0}});

    auto& pipelines = createLayer(dataset, srs, "PIPSOL", wkbLineString,
                                    {{"DRVAL1", OFTReal}, {"WATLEV", OFTInteger}, {"BURDEP", OFTReal}});
    constexpr double pipeNorth = 320.0;
    const auto pipe = [&](double x, NumericFields fields) {
        OGRLineString trace;
        trace.addPoint(x - 45.0, pipeNorth);
        trace.addPoint(x + 45.0, pipeNorth);
        addFeature(pipelines, &trace, fields);
    };
    pipe(1100.0, {{"WATLEV", 3.0}, {"DRVAL1", 14.0}});
    pipe(1300.0, {{"WATLEV", 3.0}, {"BURDEP", 2.0}});
    pipe(1500.0, {{"WATLEV", 2.0}});

    auto& pylons = createLayer(dataset, srs, "PYLONS", wkbPoint, {});
    addPoint(pylons, 1750.0, 110.0, {}); // Inside the fixture's DEPARE polygon below.
    addPoint(pylons, 1850.0, 110.0, {}); // Outside any wet area.

    auto& structures = createLayer(dataset, srs, "LNDMRK", wkbPoint,
                                    {{"ELEVAT", OFTReal}, {"VERLEN", OFTReal}, {"HEIGHT", OFTReal},
                                     {"VERDAT", OFTInteger}});
    addPoint(structures, 1500.0, 110.0, {{"ELEVAT", 3.0}, {"VERLEN", 100.0}, {"HEIGHT", 12.75}});
    addPoint(structures, 1600.0, 110.0, {{"ELEVAT", 5.0}, {"VERLEN", 7.0}});
    addPoint(structures, 1700.0, 110.0, {{"VERLEN", 14.0}});
    addPoint(structures, 1750.0, 110.0, {{"HEIGHT", 8.0}}); // M_VDAT explicitly differs.
    addPoint(structures, 1800.0, 110.0, {{"HEIGHT", 9.0}, {"VERDAT", 3.0}});

    auto& spot = createLayer(dataset, srs, "LNDELV", wkbUnknown, {{"ELEVAT", OFTReal}});
    addPoint(spot, 1600.0, 450.0, {{"ELEVAT", 0.6}});
    OGRLineString line;
    line.addPoint(2000.0, 500.0);
    line.addPoint(2400.0, 500.0);
    addFeature(spot, &line, {{"ELEVAT", 2.0}});

    auto& bridges = createLayer(dataset, srs, "BRIDGE", wkbLineString,
                              {{"VERCLR", OFTReal}, {"VERCCL", OFTReal}, {"VERCOP", OFTReal},
                               {"VERCSA", OFTReal}, {"VERDAT", OFTInteger}});
    addFeature(bridges, &line, {{"VERCLR", 20.0}, {"VERCCL", 15.0}, {"VERCOP", 44.0},
                               {"VERCSA", 20.0}, {"VERDAT", 12.0}});

    auto& tunnels = createLayer(dataset, srs, "TUNNEL", wkbLineString, {{"VERCLR", OFTReal}});
    addFeature(tunnels, &line, {{"VERCLR", 12.0}});

    auto& berth = createLayer(dataset, srs, "BERTHS", wkbPoint, {{"DRVAL1", OFTReal}});
    addPoint(berth, 1950.0, 430.0, {{"DRVAL1", 6.0}});

    auto& fairway = createLayer(dataset, srs, "FAIRWY", wkbLineString,
                                {{"DRVAL1", OFTReal}, {"DRVAL2", OFTReal}});
    OGRLineString fairwayLine;
    fairwayLine.addPoint(2050.0, 430.0);
    fairwayLine.addPoint(2250.0, 430.0);
    addFeature(fairway, &fairwayLine, {{"DRVAL1", 8.0}, {"DRVAL2", 13.0}});

    auto& areas = createLayer(dataset, srs, "DEPARE", wkbPolygon, {{"DRVAL1", OFTReal}});
    addFeature(areas, &polygon, {{"DRVAL1", 12.0}});
}

void checkMarkers(const harbor::Mesh& mesh) {
    require(!mesh.vertices.empty() && !mesh.indices.empty() && mesh.indices.size() % 3 == 0,
            "Unexpected marker mesh topology");
    std::vector<bool> drawn(mesh.vertices.size());
    for (const auto index : mesh.indices) {
        require(index < mesh.vertices.size(), "An ENC marker index is out of bounds");
        drawn[index] = true;
    }
    require(std::ranges::all_of(drawn, [](bool used) { return used; }),
            "An ENC marker vertex is never drawn");
    for (std::size_t i = 0; i < mesh.indices.size(); i += 3) {
        const auto material = mesh.vertices[mesh.indices[i]].material;
        require(mesh.vertices[mesh.indices[i + 1]].material == material &&
                    mesh.vertices[mesh.indices[i + 2]].material == material,
                "An ENC marker triangle uses multiple materials");
    }
}

bool markerAt(const harbor::Mesh& mesh, float x, float y, float z, harbor::VertexMaterial material) {
    // The test locations isolate symbols from one another, even when they share
    // the same horizontal coordinate. Check the symbol bounds without assuming
    // a common vertex layout for diamonds and unknown-depth crosses.
    constexpr float horizontalRadius = 20.0F;
    constexpr float verticalRadius = 2.0F;
    constexpr float inf = std::numeric_limits<float>::infinity();
    std::array<float, 3> minimum{inf, inf, inf};
    std::array<float, 3> maximum{-inf, -inf, -inf};
    for (const auto& vertex : mesh.vertices) {
        if (vertex.material != harbor::materialCode(material) ||
            std::abs(vertex.x - x) > horizontalRadius || std::abs(vertex.z - z) > horizontalRadius ||
            std::abs(vertex.y - y) > verticalRadius) {
            continue;
        }
        const std::array coordinates{vertex.x, vertex.y, vertex.z};
        for (std::size_t axis = 0; axis < coordinates.size(); ++axis) {
            minimum[axis] = std::min(minimum[axis], coordinates[axis]);
            maximum[axis] = std::max(maximum[axis], coordinates[axis]);
        }
    }
    constexpr float tolerance = 0.001F;
    return std::isfinite(minimum[0]) &&
        std::abs(std::midpoint(minimum[0], maximum[0]) - x) < tolerance &&
        std::abs(std::midpoint(minimum[1], maximum[1]) - y) < tolerance &&
        std::abs(std::midpoint(minimum[2], maximum[2]) - z) < tolerance;
}

void expectMarker(const harbor::Mesh& mesh, float x, float y, float z, harbor::VertexMaterial material,
                  const char* message) {
    require(markerAt(mesh, x, y, z, material), message);
}

bool hasSymbolAtLocation(const harbor::Mesh& mesh, float x, float z, harbor::VertexMaterial material) {
    return std::ranges::any_of(mesh.vertices, [&](const auto& vertex) {
        return vertex.material == harbor::materialCode(material) &&
            std::abs(vertex.x - x) < 20.0F && std::abs(vertex.z - z) < 20.0F;
    });
}

} // namespace

int main(int argc, char** argv) {
    try {
        GDALAllRegister();
        if (argc != 1) {
            if (argc != 3 || std::string_view(argv[1]) != "--benchmark-cold-enc") {
                throw std::invalid_argument("Usage: enc-features-tests [--benchmark-cold-enc ZONES_PER_SIDE]");
            }
            const auto zones = std::stoi(argv[2]);
            if (zones < 6 || zones > 24) throw std::invalid_argument("Use 6 through 24 zones per side");
            testColdPreparation(zones, true);
            return EXIT_SUCCESS;
        }
        testGeometryScale();
        testColdPreparation(6);
        auto* driver = GetGDALDriverManager()->GetDriverByName("Memory");
        require(driver != nullptr, "GDAL Memory driver unavailable");
        const Dataset fixture(driver->Create("", 0, 0, 0, GDT_Unknown, nullptr), &GDALClose);
        require(fixture != nullptr, "Cannot create ENC fixture");

        OGRSpatialReference srs;
        require(srs.importFromEPSG(3857) == OGRERR_NONE, "Cannot set projected fixture coordinates");
        populate(*fixture, srs);
        const Transform identity(OGRCreateCoordinateTransformation(&srs, &srs),
                                 &OCTDestroyCoordinateTransformation);
        require(identity != nullptr, "Cannot create test transformation");

        harbor::Mesh mesh;
        harbor::appendChartFeatures(*fixture, *identity, mesh, 12.0, 1.5);
        checkMarkers(mesh);

        using harbor::VertexMaterial;
        expectMarker(mesh, 1000.0F, -5.75F, -200.0F, VertexMaterial::depthFeature,
                     "VALSOU must be negative elevation and independent of land offset");
        expectMarker(mesh, 1100.0F, 2.25F, -200.0F, VertexMaterial::depthFeature,
                     "Negative VALSOU must place a drying object above datum");
        expectMarker(mesh, 1700.0F, 1.75F, -200.0F, VertexMaterial::depthFeature,
                     "A rock must retain its charted signed depth");
        expectMarker(mesh, 1900.0F, -1.25F, -200.0F, VertexMaterial::depthFeature,
                     "A contact obstruction must retain its charted depth");
        expectMarker(mesh, 1400.0F, -32.0F, -200.0F, VertexMaterial::depthFeature,
                     "QUASOU 6 identifies a known least depth");
        for (const float x : {1200.0F, 1300.0F, 1500.0F, 1600.0F, 1800.0F, 2100.0F, 2200.0F, 2300.0F, 2400.0F}) {
            expectMarker(mesh, x, 0.0F, -200.0F, VertexMaterial::unknownDepthFeature,
                         "A wreck or rock without a reliable least depth must have a distinct location symbol");
            require(!hasSymbolAtLocation(mesh, x, -200.0F, VertexMaterial::depthFeature),
                    "A wreck or rock without a reliable least depth became a measured contact");
        }
        require(!hasSymbolAtLocation(mesh, 1400.0F, -200.0F, VertexMaterial::unknownDepthFeature),
                "A wreck with known least depth received an unknown-depth symbol");
        require(std::ranges::any_of(mesh.vertices, [](const auto& vertex) {
            return vertex.material == harbor::materialCode(VertexMaterial::unknownDepthFeature) &&
                vertex.x >= 1980.0F && vertex.x <= 2020.0F &&
                vertex.z >= -220.0F && vertex.z <= -180.0F;
        }), "An obstruction area without depth must retain its hazard location");
        expectMarker(mesh, 1500.0F, -33.0F, -200.0F, VertexMaterial::depthLimitFeature,
                     "QUASOU 7 must retain the known safe clearance as a depth limit");
        expectMarker(mesh, 2100.0F, -34.0F, -200.0F, VertexMaterial::depthLimitFeature,
                     "A doubtful wreck depth must remain a reference value");
        expectMarker(mesh, 2200.0F, -35.0F, -200.0F, VertexMaterial::depthLimitFeature,
                     "An unreliable wreck depth must remain a reference value");
        expectMarker(mesh, 2300.0F, -36.0F, -200.0F, VertexMaterial::depthLimitFeature,
                     "A reported, unconfirmed wreck depth must remain a reference value");
        expectMarker(mesh, 2400.0F, -37.0F, -200.0F, VertexMaterial::depthLimitFeature,
                     "A wreck depth reported without survey must remain a reference value");
        require(hasSymbolAtLocation(mesh, 1100.0F, -320.0F, VertexMaterial::unknownDepthFeature),
                "A submerged pipeline needs a depth-unknown symbol when only its depth limit is charted");
        expectMarker(mesh, 1100.0F, -14.0F, -320.0F, VertexMaterial::depthLimitFeature,
                     "A pipeline depth limit must retain its charted value");
        for (const float x : {1300.0F, 1500.0F}) {
            require(!hasSymbolAtLocation(mesh, x, -320.0F, VertexMaterial::unknownDepthFeature),
                    "A buried or dry pipeline became an unknown-depth hazard");
        }
        expectMarker(mesh, 1750.0F, 0.0F, -110.0F, VertexMaterial::unknownDepthFeature,
                     "A pylon in a depth area must retain its location as a contact hazard");
        require(!hasSymbolAtLocation(mesh, 1850.0F, -110.0F, VertexMaterial::unknownDepthFeature),
                "A pylon outside a depth area became a contact hazard without wet evidence");
        expectMarker(mesh, 1950.0F, -6.0F, -430.0F, VertexMaterial::depthLimitFeature,
                     "Charted berth minimum depth is a limit");
        expectMarker(mesh, 2150.0F, -8.0F, -430.0F, VertexMaterial::depthLimitFeature,
                     "Charted fairway minimum depth is a limit");
        expectMarker(mesh, 2150.0F, -13.0F, -430.0F, VertexMaterial::depthLimitFeature,
                     "Charted fairway maximum depth is a limit");
        require(!hasSymbolAtLocation(mesh, 2150.0F, -430.0F, VertexMaterial::depthFeature) &&
                    !hasSymbolAtLocation(mesh, 2150.0F, -430.0F, VertexMaterial::unknownDepthFeature),
                "Fairway dimensions became physical hazards");
        expectMarker(mesh, 1500.0F, 14.25F, -110.0F, VertexMaterial::elevationFeature,
                     "HEIGHT is already absolute and takes priority over VERLEN");
        require(!markerAt(mesh, 1500.0F, 104.5F, -110.0F, VertexMaterial::elevationFeature),
                "A redundant VERLEN value superseded absolute HEIGHT");
        expectMarker(mesh, 1600.0F, 13.5F, -110.0F, VertexMaterial::elevationFeature,
                     "VERLEN needs a charted ELEVAT base");
        require(!hasSymbolAtLocation(mesh, 1700.0F, -110.0F, VertexMaterial::elevationFeature),
                "A charted height above an unknown base became absolute elevation");
        expectMarker(mesh, 1750.0F, 8.0F, -110.0F, VertexMaterial::elevationFeature,
                     "M_VDAT must prevent applying the cell's default height offset");
        expectMarker(mesh, 1800.0F, 9.0F, -110.0F, VertexMaterial::elevationFeature,
                     "Explicit VERDAT must prevent applying the cell's default height offset");
        expectMarker(mesh, 1600.0F, 2.1F, -450.0F, VertexMaterial::elevationFeature,
                     "Land spot elevation should be shown even without a land mesh");
        for (const auto clearance : {15.0F, 20.0F, 44.0F}) {
            expectMarker(mesh, 2200.0F, clearance, -500.0F, VertexMaterial::clearanceFeature,
                         "Bridge clearances belong at the line midpoint and in their declared datum");
        }
        require(!markerAt(mesh, 2200.0F, 12.0F, -500.0F, VertexMaterial::clearanceFeature),
                "Tunnel headroom became overhead navigation clearance");
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return EXIT_FAILURE;
    }
    return EXIT_SUCCESS;
}
