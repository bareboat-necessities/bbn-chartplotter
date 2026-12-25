/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "cm93_fixtures.hpp"

#include "charts/chart_plan.hpp"
#include "charts/charts.hpp"
#include "charts/feature_store.hpp"
#include "charts/inventory_store.hpp"
#include "downloader/provider_viewport.hpp"
#include "enc/feature_model_gdal.hpp"
#include "legacy_cm93v2/attributes.hpp"
#include "legacy_cm93v2/cm93.hpp"
#include "legacy_cm93v2/conversion.hpp"
#include "legacy_cm93v2/dictionary.hpp"
#include "legacy_cm93v2/grid.hpp"
#include "legacy_cm93v2/offsets.hpp"
#include "legacy_cm93v2/package.hpp"
#include "scheduler/worker_pool.hpp"

#include <lzma.h>
#include <ogr_geometry.h>

#include <algorithm>
#include <cstdlib>
#include <iostream>
#include <random>
#include <set>
#include <sstream>
#include <thread>

namespace {

namespace fs = std::filesystem;
using namespace chart;
using namespace chart::cm93_fixture;

void require(bool condition, std::string_view detail) {
    if (!condition) throw std::runtime_error(std::string(detail));
}

template<class Error = std::runtime_error>
void rejects(const auto& action, std::string_view detail) {
    try {
        action();
    } catch (const Error&) {
        return;
    }
    throw std::runtime_error("Accepted " + std::string(detail));
}

bool near(double a, double b, double tolerance = 1e-4) { return std::abs(a - b) < tolerance; }

cm93::Dictionary dictionary() {
    cm93::Dictionary result;
    result.readClasses(classes);
    result.readAttributes(attributes);
    return result;
}

void testNames() {
    const auto base = cm93::cellFile("charts/02940708/C/02940708.C");
    require(base && base->cell == "C02940708" && base->part == '0' && !base->compressed, "Cell file name");
    const auto part = cm93::cellFile("a2940708.c.xz");
    require(part && part->cell == "C02940708" && part->part == 'A' && part->compressed, "Added part of a cell");
    for (const auto* name : {"02940708.H", "02940708", "2940708.C", "09990708.C", "02941080.C", "1294070x.C", "12940708.C", "CM93OBJ.DIC"}) {
        require(!cm93::cellFile(name), name);
    }
    require(cm93::cellScale("G02940708")->usageBand == 6 && !cm93::cellScale("US5NYCBG"), "Cell identity");
    unsigned band = 1;
    for (const auto& scale : cm93::scales) {
        require(scale.usageBand >= band && scale.usageBand <= 6, "Finer scales must not have a broader band");
        band = scale.usageBand;
    }
    require(cm93::scaleOf('C')->usageBand == 3 && cm93::scaleOf('D')->usageBand == 4, "Bands of the coastal scales");
}

void testCell() {
    const auto writer = coast(284, 38, 4);
    const cm93::Cell cell(writer.encoded(), {});
    require(cell.edges.size() == writer.edges.size() && cell.points.size() == writer.points.size() &&
            cell.objects.size() == writer.objects && cell.rejectedObjects == 0, "Cell tables");
    const auto& extent = cell.extent();
    require(near(extent.west, -76) && near(extent.south, 38) && near(extent.east, -72) && near(extent.north, 42), "Cell extent");
    const auto corner = cell.position({65535, 0});
    require(near(corner.x, -72) && near(corner.y, 38), "Grid position");
    const auto deep = cell.soundings[1];
    require(deep.size() == 3 && deep[0].depth == 12.8 && deep[2].depth == 40, "Soundings in decimetres and metres");
    const auto& buoy = cell.objects[11];
    require(buoy.shape == cm93::Shape::point && buoy.children.size() == 1 && buoy.children[0] == 12, "Children of an object");

    // Across the antimeridian longitudes continue on one side, whatever the rounding.
    for (const double west : {160 - 1e-9, 160 + 1e-9, -200 + 1e-9}) {
        const cm93::Cell pacific(coast(west, -40, 40).encoded(), {});
        require(near(pacific.extent().west, 160) && near(pacific.extent().east, 200), "Cell across the antimeridian");
    }
    // The feature index takes no longitude beyond 180 degrees.
    const cm93::Cell beyond(coast(180, -10, 4).encoded(), {}), before(coast(176, -10, 4).encoded(), {});
    require(beyond.position({0, 0}).x == -180 && near(beyond.extent().east, -176) &&
            before.position({65535, 0}).x == 180, "Cells at the antimeridian");

    // Damage must end in an error or in fewer objects, never in a crash.
    auto encoded = writer.encoded();
    rejects<cm93::DamagedCell>([&] { cm93::Cell({encoded.begin(), encoded.end() - 1}, {}); }, "a truncated cell");
    rejects<cm93::DamagedCell>([] { cm93::Cell({}, {}); }, "an empty cell");
    auto endless = writer.plain();
    Bytes northings;
    put(northings, -1e308);
    std::ranges::copy(northings, endless.begin() + 10 + 5 * 8);
    northings.clear();
    put(northings, 1e308);
    std::ranges::copy(northings, endless.begin() + 10 + 7 * 8);
    cm93::encodeBytes(endless);
    rejects<cm93::DamagedCell>([&] { cm93::Cell(endless, {}); }, "a cell of endless height");
    // An edge serves an object once in each direction.
    CellWriter repeated{284, 38, 288, 42, {{{1000, 1000}, {2000, 2000}, {3000, 1000}}}, {}, {}, 0, {}};
    repeated.object(coastline, 2, {0, 0 | reversed});
    repeated.object(coastline, 2, std::vector<std::uint16_t>(30'000, 0));
    const cm93::Cell bounded(repeated.encoded(), {});
    require(bounded.objects.size() == 1 && bounded.rejectedObjects == 1, "Object that repeats an edge");
    std::mt19937 random(93);
    const auto dictionary = ::dictionary();
    std::size_t accepted{};
    for (int round = 0; round < 3000; ++round) {
        auto file = writer.plain();
        for (unsigned change = 0; change <= random() % 4; ++change) {
            file[10 + random() % (file.size() - 10)] = static_cast<std::uint8_t>(random());
        }
        cm93::encodeBytes(file);
        try {
            const cm93::Cell damaged(std::move(file), {});
            static_cast<void>(cm93::describe(damaged, dictionary));
            cm93::Converter("C03840852", dictionary, [](const ChartFeature&) {}, {}).convert('0', damaged);
            ++accepted;
        } catch (const cm93::DamagedCell&) {
        }
    }
    require(accepted > 100, "Small damage must not reject the whole cell");
}

void testDictionary() {
    const auto dictionary = ::dictionary();
    require(dictionary.complete() && dictionary.classes[coverage] == "_m_sor" && dictionary.classes[unlisted].empty() &&
            dictionary.attributes[height].type == cm93::ValueType::tenths, "Dictionaries with six columns");
    cm93::Dictionary basic;
    require(!basic.complete(), "Empty dictionary");
    basic.readClasses("LNDARE|77|0");
    basic.readAttributes("OBJNAM|3|aSTRING\nNATSUR|4|aLIST\nBROKEN|300|aLIST");
    require(basic.complete() && basic.attributes[3].type == cm93::ValueType::text &&
            basic.attributes[4].type == cm93::ValueType::list, "Dictionary with three columns");
    require(cm93::utf8("K\xf8" "benhavn  ") == "K\xc3\xb8" "benhavn" && cm93::utf8("K\xc3\xb8" "benhavn") == "K\xc3\xb8" "benhavn",
            "Text encoding");
    // Bytes that only look like UTF-8: too long a form, a surrogate and a number beyond Unicode.
    require(cm93::utf8("\xe0\x80\x80") == "\xc3\xa0\xe2\x82\xac\xe2\x82\xac" && cm93::utf8("\xed\xa0\x80").starts_with("\xc3\xad") &&
            cm93::utf8("\xf4\x90\x80\x80").starts_with("\xc3\xb4") && cm93::utf8("\xf0\x9f\x9a\xa2") == "\xf0\x9f\x9a\xa2",
            "Invalid UTF-8 is Windows-1252");
}

struct Records {
    std::vector<ChartFeature> all;

    [[nodiscard]] const ChartFeature& feature(int index) const {
        const auto id = "C03840852.0." + std::to_string(index);
        const auto found = std::ranges::find(all, id, &ChartFeature::sourceId);
        require(found != all.end(), id);
        return *found;
    }
    [[nodiscard]] std::size_t count(std::string_view sourceType) const {
        return static_cast<std::size_t>(std::ranges::count_if(all, [&](const auto& item) { return item.sourceType == sourceType; }));
    }
};

std::string source(const ChartFeature& feature, std::string_view name) {
    const auto* value = featureAttribute(feature.sourceAttributes, name);
    return value ? attributeText(*value) : std::string("-");
}

std::string value(const ChartFeature& feature, std::string_view name) {
    const auto* found = featureAttribute(feature.attributes, name);
    return found ? attributeText(*found) : std::string("-");
}

void testConversion() {
    const auto dictionary = ::dictionary();
    const cm93::Cell cell(coast(284, 38, 4).encoded(), {});
    const auto description = cm93::describe(cell, dictionary);
    require(description.coverage.size() == 1 && near(description.coverage[0].west, -76) &&
            near(description.coverage[0].north, 42) && description.issueDate == "20050412", "Coverage of a cell");

    Records records;
    const ChartRecordConsumer consume = [&](const ChartFeature& record) { records.all.push_back(record); };
    cm93::Converter converter("C03840852", dictionary, consume, {});
    converter.convert('0', cell);
    require(converter.result().rejected == 1 && converter.result().partAttributes == 0 &&
            converter.result().objects == cell.objects.size() - 1U, "Only the class without a name is left out");
    require(converter.result().undrawn == std::map<std::string, std::size_t>{{"_extra", 1}}, "Classes that are not drawn");
    std::set<std::string> ids;
    for (const auto& record : records.all) require(ids.insert(record.sourceId).second, "Duplicate record " + record.sourceId);

    // The S-101 feature model.
    for (const auto& [index, type] : {std::pair{0, "DataCoverage"}, {1, "LandArea"}, {2, "DepthArea"}, {3, "DepthArea"},
             {6, "Coastline"}, {7, "DepthContour"}, {8, "DepthContour"}, {9, "Sounding"}, {11, "LateralBuoy"}, {13, "Wreck"},
             {15, "Building"}, {18, "SpecialPurposeGeneralBuoy"}, {19, "Obstruction"}}) {
        require(records.feature(index).type == type, std::string(type) + " expected, not " + std::string(std::string_view(records.feature(index).type)));
    }
    require(records.feature(12).type == "LightAllAround", "Light type " + std::string(std::string_view(records.feature(12).type)));

    // S-57 spelling of the source, with the class of CM93 where it differs.
    require(records.feature(0).sourceType == "M_COVR" && source(records.feature(0), "CATCOV") == "1", "Coverage record");
    const auto& intertidal = records.feature(2);
    require(source(intertidal, "CM93_CLASS") == "ITDARE" && source(intertidal, "DRVAL2") == "0" &&
            source(intertidal, "DRVAL1") == "-" && source(intertidal, "GRUP") == "1", "Intertidal area");
    require(source(records.feature(4), "DRVAL2") == "30.3", "A float keeps its decimal digits");
    require(source(records.feature(1), "OBJNAM") == "Testland" && source(records.feature(5), "OBJNAM") == "\xc3\x8ele aux Tests",
            "Object names");
    require(source(records.feature(7), "VALDCO") == "0" && source(records.feature(9), "QUASOU") == "1,9", "Contour and lists");
    const auto& buoy = records.feature(11);
    require(source(buoy, "OBJNAM") == "Buoy One" && source(buoy, "COLOUR") == "3" && source(buoy, "PERSTA") == "--0501" &&
            source(buoy, "LNAM_REFS").find("C03840852.0.12") != std::string::npos, "Buoy attributes");
    require(source(records.feature(12), "HEIGHT") == "3.5" && value(records.feature(12), "height") == "3.5", "Light height");
    const auto& spar = records.feature(18);
    require(spar.sourceType == "BOYSPP" && source(spar, "COLOUR") == "3" && source(spar, "BOYSHP") == "5", "Waterway mark");

    // Classes that S-57 does not have bring their own drawing instructions.
    const auto& note = records.feature(14);
    require(note.type.empty() && note.sourceType == "NEWOBJ" && source(note, "CM93_CLASS") == "_texto" &&
            source(note, "OBJNAM") == "PILOT'S SURVEY 1960" && source(note, "CLSNAM") == "Chart text" &&
            source(note, "SYMINS") == "TX('PILOT''S SURVEY 1960',3,1,2,'15110',0,0,CHBLK,26)", "Text on the chart");
    const auto& traffic = records.feature(16);
    require(traffic.sourceType == "NEWOBJ" && source(traffic, "CLSNAM") == "Traffic line" &&
            source(traffic, "SYMINS") == "LS(DASH,2,CHMGD)", "Traffic line");
    require(records.feature(20).sourceType == "$ANNOTA" && source(records.feature(20), "ANTXT1") == "TESTLAND" &&
            source(records.feature(21), "OBJNAM") == "Test Bay", "Text repeats the name of an area");
    require(records.feature(22).sourceType == "$_extra" && records.feature(22).type.empty(), "Unknown class");
    // Queries look up S-57 classes without an S-101 type by their name.
    require(records.feature(23).sourceType == "M_SDAT" && source(records.feature(23), "VERDAT") == "23", "Sounding datum");

    // Neighbouring areas refer to the same edge in opposite directions.
    require(records.count("Edge") == cell.edges.size() && records.count("ConnectedNode") == 13, "Edges and their nodes");
    const auto edges = [&](int index) {
        const auto* list = featureAttribute(records.feature(index).sourceAttributes, "NAME_RCID");
        require(list && std::holds_alternative<std::vector<std::int64_t>>(*list), "Edge references");
        return std::get<std::vector<std::int64_t>>(*list);
    };
    const auto contour = edges(8).front();
    require(std::ranges::count(edges(3), contour) == 1 && std::ranges::count(edges(4), contour) == 1,
            "The contour lies between two depth areas");
    const auto coast = std::ranges::find(records.all, "Edge:" + std::to_string(edges(6).front()), &ChartFeature::sourceId);
    require(coast != records.all.end() && source(*coast, "QUAPOS") == "4", "Position quality of an edge");

    const auto deep = featureGeometry(records.feature(4));
    require(deep && deep->getGeometryType() == wkbPolygon && deep->toPolygon()->getNumInteriorRings() == 1 && deep->IsValid(),
            "Area with a hole");
    const auto soundings = featureGeometry(records.feature(10));
    require(soundings && wkbFlatten(soundings->getGeometryType()) == wkbMultiPoint &&
            soundings->toMultiPoint()->getGeometryRef(2)->getZ() == 40, "Soundings keep their depth");

    // A second file continues the numbers of the first.
    converter.convert('A', cell);
    ids.clear();
    for (const auto& record : records.all) require(ids.insert(record.sourceId).second, "Duplicate record " + record.sourceId);

    // Without a coverage object the whole rectangle counts.
    CellWriter empty{284, 38, 288, 42, {}, {}, {{100, 100}}, 0, {}};
    empty.object(obstruction, 1, {0});
    records.all.clear();
    cm93::Converter("C03840852", dictionary, consume, {}).convert('0', cm93::Cell(empty.encoded(), {}));
    require(records.count("M_COVR") == 1 && featureGeometry(records.all.back())->getGeometryType() == wkbPolygon, "Coverage of a bare cell");
}

// The east and north shift in metres of each object against the unshifted cell.
std::map<std::string, std::pair<int, int>> shifts(const CellWriter& writer) {
    const auto dictionary = ::dictionary();
    const cm93::Cell cell(writer.encoded(), {});
    const auto convert = [&](bool apply) {
        std::map<std::string, OGREnvelope> result;
        const ChartRecordConsumer consume = [&](const ChartFeature& record) {
            if (const auto geometry = featureGeometry(record)) geometry->getEnvelope(&result[record.sourceId]);
        };
        cm93::Converter("C03840852", dictionary, consume, {}, apply).convert('0', cell);
        return result;
    };
    const auto before = convert(false), after = convert(true);
    std::map<std::string, std::pair<int, int>> result;
    for (const auto& [id, box] : before) {
        const auto& moved = after.at(id);
        const auto from = mercator(box.MinX, box.MinY), to = mercator(moved.MinX, moved.MinY);
        constexpr double sphere = 6378388. / 6378137; // Of CM93 and of the projection above.
        result[id] = {static_cast<int>(std::lround((to.x - from.x) * sphere)), static_cast<int>(std::lround((to.y - from.y) * sphere))};
    }
    return result;
}

void testOffsets() {
    const auto dictionary = ::dictionary();
    const auto largest = [&](const CellWriter& writer) {
        return cm93::Offsets(cm93::Cell(writer.encoded(), {}), dictionary).largest();
    };
    require(largest(coast(284, 38, 4)) == 0 && largest(coast(284, 38, 4, 0.5F, 0.5F)) == 0 &&
            near(largest(coast(284, 38, 4, 300, -400)), 500), "Largest offset of a cell");
    // One offset moves the whole cell, against its sign.
    for (const auto& [id, shift] : shifts(coast(284, 38, 4, 300, -400))) {
        require(shift == std::pair{-300, 400}, id + " has another shift");
    }
    for (const auto broken : {std::numeric_limits<float>::infinity(), 2e6F}) {
        require(largest(coast(284, 38, 4, broken, 0)) == 0, "Damaged offset");
        for (const auto& [id, shift] : shifts(coast(284, 38, 4, broken, 0))) require(shift == std::pair{0, 0}, id);
    }
    const cm93::Cell cell(coast(284, 38, 4, 5000, 0).encoded(), {});
    require(near(cm93::describe(cell, dictionary).coverage.at(0).west, -76) &&
            near(cm93::describe(cell, dictionary, true).coverage.at(0).west, -76.0449, 1e-3), "Shifted coverage");

    // Each of two areas moves what lies in it.
    CellWriter two{284, 38, 288, 42, {}, {}, {{10000, 30000}, {50000, 30000}, {33000, 30000}}, 0, {}};
    const auto square = [&](std::uint16_t west, std::uint16_t east) {
        two.edges.push_back({{west, 1000}, {east, 1000}, {east, 60000}, {west, 60000}, {west, 1000}});
        return std::vector<std::uint16_t>{static_cast<std::uint16_t>(two.edges.size() - 1)};
    };
    two.object(coverage, 4, square(1000, 32000), Values{}.real(offsetEast, 100));
    two.object(coverage, 4, square(34000, 64000), Values{}.real(offsetNorth, -200));
    for (const std::uint16_t point : {0, 1, 2}) two.object(obstruction, 1, {point});
    const auto moved = shifts(two);
    const auto shift = [&](int index) { return moved.at("C03840852.0." + std::to_string(index)); };
    require(near(largest(two), 200) && shift(0) == std::pair{-100, 0} && shift(1) == std::pair{0, 200} && shift(2) == shift(0) &&
            shift(3) == shift(1) && shift(4) == std::pair{0, 0}, "Offsets of two areas");

    // Lines and areas across both keep their ends on the nodes of their edges.
    two.edges.push_back({{20000, 30000}, {33000, 31000}, {40000, 30000}});
    const auto crossing = static_cast<std::uint16_t>(two.edges.size() - 1);
    two.object(coastline, 2, {crossing});
    std::map<std::string, std::unique_ptr<OGRGeometry>> shapes;
    std::map<std::string, std::pair<std::string, std::string>> nodes;
    const ChartRecordConsumer consume = [&](const ChartFeature& record) {
        shapes[record.sourceId] = featureGeometry(record);
        if (record.sourceType == "Edge") nodes[record.sourceId] = {source(record, "NAME_RCID_0"), source(record, "NAME_RCID_1")};
    };
    cm93::Converter("C03840852", dictionary, consume, {}, true).convert('0', cm93::Cell(two.encoded(), {}));
    const auto same = [](const OGRPoint& a, const OGRPoint& b) { return a.getX() == b.getX() && a.getY() == b.getY(); };
    const auto ends = [](const OGRGeometry& line) {
        OGRPoint first, last;
        line.toLineString()->StartPoint(&first);
        line.toLineString()->EndPoint(&last);
        return std::pair{first, last};
    };
    for (const auto& [id, node] : nodes) {
        const auto [first, last] = ends(*shapes.at(id));
        require(same(first, *shapes.at("ConnectedNode:" + node.first)->toPoint()) &&
                same(last, *shapes.at("ConnectedNode:" + node.second)->toPoint()), "A shifted edge leaves its nodes");
    }
    const auto edge = shapes.find("Edge:" + std::to_string(crossing + 1));
    require(nodes.size() == 3 && edge != shapes.end() && shapes.at("C03840852.0.5")->Equals(edge->second.get()),
            "A shifted line leaves its edge");
}

Bytes compress(const Bytes& bytes) {
    Bytes result(lzma_stream_buffer_bound(bytes.size()));
    std::size_t size{};
    require(lzma_easy_buffer_encode(6, LZMA_CHECK_CRC64, nullptr, bytes.data(), bytes.size(), result.data(), &size, result.size()) ==
            LZMA_OK, "Compress a cell");
    result.resize(size);
    return result;
}

void testImport(const fs::path& directory) {
    const auto charts = directory / "charts", cache = directory / "cache";
    writeCharts(charts);
    // A compressed cell with a second part, and files that are no cells.
    write(charts / "03840840" / "C" / "03840840.C.xz", compress(coast(280, 38, 4).encoded()));
    write(charts / "03840840" / "C" / "A3840840.C.xz", compress(coast(280, 38, 4).encoded()));
    write(charts / "03840864" / "C" / "03840864.C", Bytes(400, 7));
    write(charts / "README.TXT", "No chart");

    std::ostringstream report;
    const auto first = importCm93Charts(charts, cache, report, {.workers = 2});
    require(first.imported == 5 && first.retained == 0 && first.rejected == 1 && report.str().find("C03840864") != std::string::npos,
            "First import: " + report.str());
    const auto again = importCm93Charts(charts, cache, report, {.workers = 2});
    require(again.imported == 0 && again.retained == 5, "Unchanged cells are retained");
    auto changed = coast(284, 38, 4);
    changed.points[1].x += 100;
    write(charts / "03840852" / "C" / "03840852.C", changed.encoded());
    // Part of the collection finds the dictionaries above it and keeps the other cells.
    const auto partial = importCm93Charts(charts / "03840852", cache, report);
    require(partial.imported == 1 && partial.retained == 0 && partial.withOffsets == 0, "Changed cell");
    // Another treatment of offsets replaces the cells.
    const auto installed = [&] { return readCm93Catalogue(providerCataloguePath(cache, ChartProvider::cm93), {}); };
    const auto versionOf = [&] {
        for (const auto& cell : installed()) if (cell.id() == "cm93:F03900858") return cell.packageVersion;
        throw std::runtime_error("Installed cell");
    };
    const auto harbour = charts / "03900858" / "F";
    write(harbour / "03900858.F", coast(286, 40, 1. / 3, 30, 40).encoded());
    const auto stated = importCm93Charts(harbour, cache, report);
    const auto unshifted = versionOf();
    const auto applied = importCm93Charts(harbour, cache, report, {.applyOffsets = true});
    require(stated.withOffsets == 1 && near(stated.largestOffset, 50) && applied.imported == 1 && applied.withOffsets == 1 &&
            versionOf() != unshifted, "Import with offsets");
    require(importCm93Charts(harbour, cache, report, {.applyOffsets = true}).retained == 1, "Shifted cells are retained");
    require(importCm93Charts(harbour, cache, report).imported == 1 && versionOf() == unshifted, "Import without offsets again");

    const auto path = providerCataloguePath(cache, ChartProvider::cm93);
    require(readCm93Catalogue(path, {}).size() == 5, "Catalogue of all imports");
    const auto catalogue = openProviderCatalogue(ChartProvider::cm93, cache, {}, /*offline=*/false, {});
    const auto& cell = catalogue->at("cm93:C03840852");
    require(cell.usage == 3 && cell.compilationScale == 200'000 && cell.issueDate == "20050412" &&
            fs::is_regular_file(providerPackagePath(cache, cell)), "Catalogue cell");
    const auto package = cm93::readPackage(providerPackagePath(cache, catalogue->at("cm93:C03840840")));
    require(package.parts.size() == 2 && package.parts[0].name == '0' && package.parts[1].name == 'A' &&
            package.dictionary.classes[unlisted].empty(), "Package with two parts");

    // A name in capitals is a compressed copy too, which the plain file precedes.
    const auto copies = directory / "copies", copiesCache = directory / "copies-cache";
    write(copies / "CM93OBJ.DIC", classes);
    write(copies / "ATTRLUT.DIC", attributes);
    write(copies / "03840852.C.XZ", Bytes(400, 7));
    CellWriter small{284, 38, 288, 42, {}, {}, {{100, 100}}, 0, {}};
    small.object(wreck, 1, {0}, Values{}.real(soundedDepth, std::numeric_limits<float>::infinity()).byte(wreckCategory, 2));
    write(copies / "03840852.c", small.encoded());
    require(importCm93Charts(copies, copiesCache, report).imported == 1, "Plain file next to a compressed copy");
    const auto packedCells = [&] { return readCm93Catalogue(providerCataloguePath(copiesCache, ChartProvider::cm93), {}); };
    const auto packagePath = providerPackagePath(copiesCache, packedCells().at(0));
    require(cm93::readPackage(packagePath).dictionary.attributes[soundedDepth].type == cm93::ValueType::real,
            "Type of a value that is not finite");
    require(cm93::packageContentBytes(packagePath) > small.encoded().size() && cm93::packageContentBytes(copies / "CM93OBJ.DIC") == 0 &&
            cm93PreparationBytes(packagePath) > 6 * small.encoded().size(), "Memory to read a package");
    // A cell with an unreadable part is imported again until the part can be read.
    write(copies / "A3840852.C", Bytes(400, 7));
    const auto incomplete = importCm93Charts(copies, copiesCache, report);
    const auto partVersion = packedCells().at(0).packageVersion;
    require(incomplete.imported == 1 && importCm93Charts(copies, copiesCache, report).imported == 1 &&
            packedCells().at(0).packageVersion == partVersion, "Cell with an unreadable part");
    write(copies / "A3840852.C", small.encoded());
    require(importCm93Charts(copies, copiesCache, report).imported == 1 && packedCells().at(0).packageVersion != partVersion &&
            importCm93Charts(copies, copiesCache, report).retained == 1, "Repaired part of a cell");
    // Imports at the same time leave a catalogue that describes the packages.
    for (int round = 0; round < 5; ++round) {
        {
            std::vector<std::jthread> imports;
            for (const bool apply : {false, true}) {
                imports.emplace_back([&, apply] {
                    std::ostringstream ignored;
                    importCm93Charts(copies, copiesCache, ignored, {.applyOffsets = apply});
                });
            }
        }
        const bool applied = cm93::readPackage(packagePath).applyOffsets;
        require(importCm93Charts(copies, copiesCache, report, {.applyOffsets = applied}).retained == 1, "Imports at the same time");
    }

    // The spatial inventory lists what the catalogue has.
    const InventoryStore inventory(cache / "chart-inventory.sqlite");
    const auto listed = inventory.candidates("cm93 provider catalogue", {-74.5, 39, -74.4, 39.1}, ChartProvider::cm93);
    require(listed.size() == 2 && std::ranges::all_of(listed, [](const auto& item) { return item.standard == InventoryStandard::cm93; }),
            "Indexed catalogue");

    rejects([&] { importCm93Charts(directory / "nothing", cache, report); }, "a missing folder");
    write(directory / "bare" / "03840852.C", changed.encoded());
    rejects([&] { importCm93Charts(directory / "bare", cache, report); }, "cells without dictionaries");
    rejects([&] { importCm93Charts(charts / "CM93ATTR", cache, report); }, "a folder without cells");
    require(openProviderCatalogue(ChartProvider::cm93, directory / "unused", {}, false, {})->empty(), "No import yet");
}

void testBands(const fs::path& cache) {
    const std::shared_ptr<const ProviderCatalogue> catalogue = openProviderCatalogue(ChartProvider::cm93, cache, {}, true, {});
    ProviderViewportIndex index;
    ChartProviderSelection providers{0};
    providers.set(ChartProvider::cm93, true);
    const auto cells = [&](ChartArea area, unsigned band, bool quilt = false) {
        ChartViewport viewport{area, band, std::pair{(area.west + area.east) / 2, (area.south + area.north) / 2}};
        if (quilt) viewport.quilt = std::make_shared<ChartQuilt>();
        std::vector<ChartInventoryCell> found;
        index.append(found, catalogue, cache, viewport, providers);
        std::map<std::string, bool> names;
        for (const auto& cell : found) names.emplace(cell.cell, cell.pianoOnly);
        return names;
    };
    using Names = std::map<std::string, bool>;
    const ChartArea harbour{-73.95, 40.05, -73.75, 40.25}, coastal{-74.5, 39.5, -73, 41};
    require(cells(harbour, 5) == Names{{"A03600840", false}, {"C03840852", false}, {"D03900858", false}, {"F03900858", false}},
            "All bands up to the view");
    require(cells(coastal, 3).contains("C03840852") && cells(coastal, 3).contains("A03600840"), "Coastal view");
    // The view is a little finer than a band without charts there.
    require(cells({-73.9, 40.1, -73.7, 40.2}, 3).contains("F03900858"), "Finer cells fill gaps");
    const ChartArea wide{-77.5, 37, -71.5, 43};
    require(!cells(wide, 2).contains("F03900858") && !cells(wide, 2, true).contains("F03900858"), "Tiny cells of a wide view");
    const ChartArea around{-75.4, 38.65, -72.4, 41.65};
    require(!cells(around, 2).contains("F03900858") && cells(around, 2, true).at("F03900858"), "Finer scales on the piano");
}

void testLoading(const fs::path& cache) {
    ChartSources sources;
    sources.cacheDirectory = cache;
    sources.enableNoaa = false;
    sources.offline = true;
    sources.prefetchNm = 0;
    sources.providers = {ChartProvider::cm93};
    sources.providerCatalogue = openProviderCatalogue(ChartProvider::cm93, cache, {}, true, {});
    sources.remoteCells = {"cm93:A03600840", "cm93:C03840852", "cm93:D03900858", "cm93:F03900858"};
    const auto load = [&] {
        std::map<std::string, Chart> charts;
        WorkerPool workers(2);
        streamCharts(sources, [&](Chart chart) {
            const auto id = chart.id();
            charts.emplace(id, std::move(chart));
        }, {}, {}, &workers);
        return charts;
    };
    const auto prepared = load();
    require(prepared.size() == 4, "All cells are prepared");
    for (const auto& [id, band] : {std::pair{"cm93:A03600840", 1U}, {"cm93:C03840852", 3U}, {"cm93:D03900858", 4U}, {"cm93:F03900858", 5U}}) {
        const auto& chart = prepared.at(id);
        require(!chart.tiles.empty() && chart.usageBand == band && chart.warning.empty(), "Band of a prepared chart");
    }
    const InventoryStore inventory(cache / "chart-inventory.sqlite");
    const auto installed = inventory.active("installed", "cm93:C03840852", true);
    require(installed && installed->cell.provider == ChartProvider::cm93 && installed->cell.usageBand == 3 &&
            installed->cell.compilationScale == 200'000 && installed->standard == InventoryStandard::cm93 &&
            installed->cell.issueDate == "20050412" && !installed->polygons.empty() && !installed->generationManifest.empty(),
            "Installed chart in the inventory");
    // The next session reads the prepared mesh of the same generation.
    const auto fingerprint = installed->cell.fingerprint;
    const auto reopened = load();
    require(reopened.size() == 4 && reopened.at("cm93:C03840852").usageBand == 3 &&
            inventory.active("installed", "cm93:C03840852", false)->cell.fingerprint == fingerprint, "Prepared chart is reused");
    // The cached sweep finds the same cells.
    const auto cached = discoverCachedEncSources(cache, false, sources.providers, nullptr, {});
    require(cached.archives.size() == 5 && cached.errors.empty(), "Cached cells");
}

void testAntimeridian(const fs::path& directory) {
    const auto charts = directory / "pacific", cache = directory / "pacific-cache";
    write(charts / "CM93OBJ.DIC", cm93_fixture::classes);
    write(charts / "ATTRLUT.DIC", cm93_fixture::attributes);
    write(charts / "01500480.Z", coast(160, -40, 40).encoded());
    std::ostringstream report;
    require(importCm93Charts(charts, cache, report).imported == 1, "Import a cell across the antimeridian");
    ChartSources sources;
    sources.cacheDirectory = cache;
    sources.enableNoaa = false;
    sources.offline = true;
    sources.providers = {ChartProvider::cm93};
    sources.providerCatalogue = openProviderCatalogue(ChartProvider::cm93, cache, {}, true, {});
    sources.remoteCells = {"cm93:Z01500480"};
    std::vector<Chart> loaded;
    WorkerPool workers(2);
    streamCharts(sources, [&](Chart chart) { loaded.push_back(std::move(chart)); }, {}, {}, &workers);
    require(loaded.size() == 1 && !loaded[0].tiles.empty() && loaded[0].usageBand == 1 &&
            near(loaded[0].bounds.west, mercator(160, 0).x, 100) && near(loaded[0].bounds.east, mercator(200, 0).x, 100),
            "Mesh across the antimeridian");
    const auto found = [&](Bounds view) {
        return std::ranges::any_of(sources.providerCatalogue->at("cm93:Z01500480").coverage,
                                   [&](Bounds area) { return providerCoverageIntersects(area, view); });
    };
    require(found({170, -30, 171, -29}) && found({-171, -30, -170, -29}) && !found({-159, -30, -158, -29}),
            "Both sides of the antimeridian");
    // The index finds the objects on either side.
    const FeatureStore index(cache / "features.sqlite");
    const auto indexed = [&](std::string type, FeatureQueryExtent area) { return index.search({{}, std::move(type), area}).size(); };
    require(indexed("WRECKS", {-175, -40, -170, 0}) == 1 && indexed("WRECKS", {170, -40, 180, 0}) == 0 &&
            indexed("LNDARE", {160, -40, 170, 0}) == 1 && indexed("LNDARE", {-180, -40, -168, 0}) == 1, "Objects on one side");
    // The shallow water lies across, from 173 E to 179 W. Navigation compares its exact shape.
    const auto version = index.search({{}, "WRECKS", {}}).at(0).datasetVersion();
    const auto shallow = [&](FeatureQueryExtent area) {
        constexpr std::string_view types[]{"DEPARE"};
        bool found{};
        require(index.visitVersionSpatialRecords(version, area, types, [&](std::size_t, const ChartFeature& record) {
            found |= source(record, "DRVAL2") == "5";
        }), "Indexed cell");
        return found;
    };
    require(shallow({175, -30, 176, -29}) && shallow({-179.8, -30, -179.7, -29}) && shallow({179, -30, -179, -29}) &&
            !shallow({-165, -30, -164, -29}) && !shallow({0, -30, 10, -29}), "Area across the antimeridian");
}

void testPriority() {
    const auto select = [](std::vector<CoverageCandidate> candidates) {
        const CoverageRequest request{{0, 0, 1, 1}, 3, 0};
        return selectCoverage(request, candidates, {}).charts;
    };
    const auto candidate = [](std::string id, unsigned band) {
        CoverageCandidate result;
        result.id = std::move(id);
        result.band = band;
        result.footprints = {{0, 0, 1, 1}};
        result.usable = true;
        return result;
    };
    const auto order = select({candidate("cm93:C03840852", 3), candidate("US3NY01M", 3), candidate("cm93:B03600840", 2)});
    require(order == std::vector<std::string>{"cm93:B03600840", "US3NY01M", "cm93:C03840852"},
            "An official chart goes first within its band");
}

} // namespace

int main(int argc, char** argv) {
    if (argc == 3 && std::string_view(argv[1]) == "--write") {
        writeCharts(argv[2]);
        return EXIT_SUCCESS;
    }
    const auto directory = fs::temp_directory_path() / ("cm93-tests-" + std::to_string(std::random_device{}()));
    int result = EXIT_SUCCESS;
    try {
        fs::create_directories(directory);
        testNames();
        testDictionary();
        testCell();
        testConversion();
        testOffsets();
        testPriority();
        testImport(directory);
        testBands(directory / "cache");
        testLoading(directory / "cache");
        testAntimeridian(directory);
    } catch (const std::exception& error) {
        std::cerr << "cm93-tests: " << error.what() << '\n';
        result = EXIT_FAILURE;
    }
    std::error_code ignored;
    fs::remove_all(directory, ignored);
    return result;
}
