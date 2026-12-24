/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "charts/chart_inventory.hpp"
#include "enc/feature_model.hpp"
#include "enc/s101_text.hpp"
#include "enc/s101_updates.hpp"
#include "enc/s57_crosswalk.hpp"
#include "portrayal/chart1_patterns.hpp"
#include "portrayal/enc.hpp"
#include "portrayal/portrayal.hpp"
#include "portrayal/portrayal_bundle.hpp"
#include "s101_dataset.hpp"

#include <cpl_vsi.h>
#include <gdal_priv.h>

#include <array>
#include <functional>
#include <iostream>
#include <map>
#include <memory>
#include <stdexcept>

namespace {

namespace fs = std::filesystem;
using s101_test::Attribute;
using s101_test::Change;
using s101_test::Dataset;

constexpr auto chartFile = "101XX00TEST1.000";

void require(bool result, const std::string& message) {
    if (!result) throw std::runtime_error(message);
}

void requireText(const std::string& name, std::string_view text, std::string_view part) {
    const bool found = part.empty() ? text.empty() : text.find(part) != text.npos;
    require(found, name + ": expected \"" + std::string(part) + "\" in \"" + std::string(text) + '"');
}

// Two depth areas side by side, a sector light, a buoy with its name placed
// apart, and a restricted area whose outer edge is masked.
struct ChartOptions {
    std::string product{"2.0.0"};
    std::string edition{"1.0"};
    std::string issued{"20260101"};
    std::string buoy{"LateralBuoy"};
    std::string extraType{};
    std::vector<unsigned> masked{5, 6, 7};
};

Dataset testChart(const ChartOptions& options = {}) {
    Dataset chart;
    chart.product = options.product;
    chart.edition = options.edition;
    chart.issued = options.issued;
    chart.information(1, "ContactDetails", {{"communicationChannel", "[VHF0012]"}, {"information", ""}, {"language", "eng", 2},
                                            {"text", "Call before entry", 2}});
    const std::vector<s101_test::Position> corners{{10, 54}, {10.02, 54}, {10.02, 54.02}, {10, 54.02}, {10.04, 54}, {10.04, 54.02}};
    for (unsigned id = 1; id <= corners.size(); ++id) chart.point(id, corners[id - 1]);
    chart.point(7, {10.01, 54.01});
    chart.point(8, {10.03, 54.01});
    chart.point(9, {10.035, 54.015});
    constexpr std::array<std::pair<unsigned, unsigned>, 7> edges{{{1, 2}, {2, 3}, {3, 4}, {4, 1}, {2, 5}, {5, 6}, {6, 3}}};
    for (unsigned id = 1; id <= edges.size(); ++id) {
        const auto [first, last] = edges[id - 1];
        chart.curve(id, first, last, {corners[first - 1], corners[last - 1]});
    }
    chart.surface(1, {-4, -3, -2, -1}); // Clockwise.
    chart.surface(2, {2, -7, -6, -5});
    chart.surface(3, {-4, -3, -7, -6, -5, -1});
    chart.soundings(1, {{{10.005, 54.005}, 3.2}, {{10.025, 54.005}, 12.5}});

    chart.feature({.id = 1, .type = "DataCoverage", .attributes = {{"maximumDisplayScale", "22000"}, {"minimumDisplayScale", "90000"}},
                   .spatial = {Dataset::surfaceRecord, 3}});
    chart.feature({.id = 2, .type = "DepthArea", .attributes = {{"depthRangeMinimumValue", "0"}, {"depthRangeMaximumValue", "5"}},
                   .spatial = {Dataset::surfaceRecord, 1}});
    chart.feature({.id = 3, .type = "DepthArea", .attributes = {{"depthRangeMinimumValue", "10"}, {"depthRangeMaximumValue", "20"}},
                   .spatial = {Dataset::surfaceRecord, 2}});
    chart.feature({.id = 4, .type = "LightSectored", .attributes = {
                       {"sectorCharacteristics", ""}, {"lightCharacteristic", "2", 1}, {"signalPeriod", "10", 1},
                       {"lightSector", "", 1}, {"colour", "3", 4}, {"valueOfNominalRange", "8", 4}, {"sectorLimit", "", 4},
                       {"sectorLimitOne", "", 7}, {"sectorBearing", "350", 8}, {"sectorLimitTwo", "", 7}, {"sectorBearing", "90.5", 10},
                       {"lightSector", "", 1, 2}, {"colour", "4", 12}, {"directionalCharacter", "", 12}, {"orientation", "", 14},
                       {"orientationValue", "123", 15}},
                   .spatial = {Dataset::pointRecord, 7}});
    chart.feature({.id = 5, .type = options.buoy, .attributes = {
                       {"buoyShape", "1"}, {"categoryOfLateralMark", "1"}, {"colour", "4"}, {"scaleMinimum", "45000"},
                       {"featureName", ""}, {"language", "deu", 5}, {"name", "Grüne Tonne", 5}, {"nameUsage", "2", 5},
                       {"featureName", "", 0, 2}, {"language", "eng", 9}, {"name", "Green buoy", 9}, {"nameUsage", "1", 9}},
                   .spatial = {Dataset::pointRecord, 8}, .features = {{6, "TextAssociation", "theCartographicText"}},
                   .scaleMaximum = 0x7fffffff});
    chart.feature({.id = 6, .type = "TextPlacement", .attributes = {{"textOffsetBearing", "90"}, {"textOffsetDistance", "10"}, {"textType", "1"}},
                   .spatial = {Dataset::pointRecord, 9}});
    chart.feature({.id = 7, .type = "RestrictedArea", .attributes = {{"restriction", "7"}, {"restriction", "1", 0, 2}},
                   .spatial = {Dataset::surfaceRecord, 2}, .information = {{1, "AdditionalInformation", "theInformation"}}, .masked = options.masked});
    chart.feature({.id = 8, .type = "Sounding", .spatial = {Dataset::multiPointRecord, 1}});
    if (!options.extraType.empty()) chart.feature({.id = 9, .type = options.extraType, .spatial = {Dataset::surfaceRecord, 1}});
    return chart;
}

// Each update paints the buoy in its own colour.
Dataset testUpdate(unsigned number, std::string edition, std::string issued) {
    Dataset update;
    update.update = true;
    update.edition = std::move(edition);
    update.issued = std::move(issued);
    if (update.edition != "0") {
        update.feature({.id = 5, .type = "LateralBuoy", .attributes = {{"colour", std::to_string(4 + number), 0, 1, Change::modify}},
                        .change = Change::modify, .version = number + 1});
    }
    return update;
}

const chart::ChartFeature* featureOf(const chart::ChartDataset& chart, std::string_view type) {
    const auto found = std::ranges::find_if(chart.features, [&](const auto& feature) {
        return feature.kind == chart::RecordKind::feature && feature.type == type;
    });
    return found == chart.features.end() ? nullptr : &*found;
}

std::string valueOf(const chart::ChartFeature* feature, std::string_view attribute) {
    const auto* value = feature ? chart::featureAttribute(feature->attributes, attribute) : nullptr;
    return value ? chart::attributeText(*value) : std::string{};
}

void testMissingDriver(const fs::path& file) {
    try {
        const auto chart = chart::readChartDataset(file);
    } catch (const std::exception& error) {
        for (const auto& part : {file.string(), std::string("GDAL 3.14")}) requireText("Missing driver", error.what(), part);
        return;
    }
    throw std::runtime_error("An S-101 chart opened without the S-101 driver");
}

// Leaves a well-formed file that does not match its own record counts.
void dropLastRecord(std::string& bytes) {
    std::size_t last = 0;
    for (std::size_t next = 0; next < bytes.size(); next += std::stoul(bytes.substr(next, 5))) last = next;
    bytes.resize(last);
}

void testOpening(const fs::path& scratch) {
    struct Case {
        std::string name;
        ChartOptions options;
        std::string warning;
        std::string error{};
        std::string keep{"LateralBuoy"}; // A type that the opened chart must have.
        std::function<void(std::string&)> damage{};
    };
    const std::vector<Case> cases{
        {"current edition", {}, ""},
        {"type of catalogue 2.1.0", {.extraType = "HighConfidenceDepthArea"}, "", "", "HighConfidenceDepthArea"},
        {"unknown type", {.extraType = "FutureArea"}, "Not in the feature catalogue: FutureArea", "", "FutureArea"},
        {"geometry of another edition", {.extraType = "LateralBeacon"}, "Not in the feature catalogue: LateralBeacon (surface)", "", "LateralBeacon"},
        {"test edition", {.product = "1.1.0", .buoy = "BuoyLateral"}, "Test data of edition 1.1.0", "", "LateralBuoy"},
        {"aliases are for 1.x only", {.buoy = "BuoyLateral"}, "Not in the feature catalogue: BuoyLateral", "", "BuoyLateral"},
        {"truncated", {}, "", "is encrypted or damaged", "", [](std::string& bytes) { bytes.resize(bytes.size() * 2 / 3); }},
        {"missing record", {}, "", "Cannot open S-101 chart", "", dropLastRecord},
        {"missing record and unknown type", {.extraType = "FutureArea"}, "", "Cannot open S-101 chart", "", dropLastRecord},
        {"encrypted", {}, "", "Encrypted charts are not supported", "", [](std::string& bytes) {
             for (auto& byte : bytes) byte = static_cast<char>(byte ^ 0x5a);
         }},
    };
    int number = 0;
    for (const auto& test : cases) {
        auto bytes = testChart(test.options).bytes();
        if (test.damage) test.damage(bytes);
        const auto file = scratch / std::to_string(++number) / chartFile;
        fs::create_directories(file.parent_path());
        std::ofstream(file, std::ios::binary) << bytes;
        require(chart::isS101Cell(file), test.name + ": not recognized as S-101");
        std::string error;
        try {
            const auto chart = chart::readChartDataset(file);
            requireText(test.name, chart::s101ChartWarning(chart.metadata), test.warning);
            require(featureOf(chart, test.keep), test.name + ": lost the feature " + test.keep);
        } catch (const std::exception& failure) {
            error = failure.what();
        }
        requireText(test.name, error, test.error);
    }
}

void testRecords(const fs::path& scratch) {
    const auto file = scratch / "records" / chartFile;
    testChart().write(file);
    const auto chart = chart::readChartDataset(file);
    require(chart.metadata.standard == chart::EncStandard::s101 && chart.metadata.compilationScale == 22'000 &&
            chart.metadata.edition == "1" && chart.metadata.update == "0" && chart::datasetIssueDate(chart.metadata) == "20260101",
            "The S-101 dataset description changed");
    struct Case { std::string_view type, attribute, value; };
    constexpr Case cases[]{
        {"LightSectored", "sectorCharacteristics.lightCharacteristic", "2"},
        {"LightSectored", "sectorCharacteristics.lightSector[1].colour", "3"},
        {"LightSectored", "sectorCharacteristics.lightSector[1].sectorLimit.sectorLimitTwo.sectorBearing", "90.5"},
        {"LightSectored", "sectorCharacteristics.lightSector[2].directionalCharacter.orientation.orientationValue", "123"},
        {"RestrictedArea", "restriction", "7,1"},
        {"LateralBuoy", "featureName[2].name", "Green buoy"},
        {"LateralBuoy", "scaleMinimum", "45000"},
        {"LateralBuoy", "scaleMaximum", ""},
    };
    for (const auto& [type, attribute, expected] : cases) {
        const auto value = valueOf(featureOf(chart, type), attribute);
        require(value == expected, std::string(attribute) + ": expected " + std::string(expected) + ", got " + value);
    }
    const auto& area = *featureOf(chart, "RestrictedArea");
    require(std::ranges::count(area.links, "mask", [](const auto& link) { return link.association.text(); }) == 3 &&
            std::ranges::any_of(area.links, [](const auto& link) { return link.kind == chart::RecordKind::information; }),
            "The restricted area lost its masked edges or its contacts");
}

struct Drawing {
    std::map<std::string, std::vector<std::string>> commands; // By feature type.
    std::map<std::string, chart::EncPoint> points;
    std::size_t boundary{}; // Vertices of the restricted area's line.
};

Drawing draw(const chart::ChartDataset& dataset, const fs::path& workspace, const chart::PortrayalSettings& settings) {
    auto catalogue = std::make_shared<chart::PreparedCatalogue>();
    catalogue->rules = {
        {"S100Scripting", R"(
            function CreateScaledDecimal(value, scale)
                return {Value = value, Scale = scale, ToNumber = function(self) return self.Value / 10 ^ self.Scale end}
            end
            function contains(items, values)
                for _, item in ipairs(type(items) == 'table' and items or {items}) do
                    for _, value in ipairs(values) do if item == value then return true end end
                end
                return false
            end
            return {}
        )"},
        {"SNDFRM04", "return {}"},
        {"DepthArea", R"(
            function DepthArea(feature, portrayal, context)
                local shallow = feature.depthRangeMinimumValue:ToNumber() < context.SafetyContour:ToNumber()
                portrayal:AddInstructions('ViewingGroup:13030;DrawingPriority:3;ColorFill:' .. (shallow and 'DEPVS' or 'DEPDW'))
            end
        )"},
        {"RestrictedArea", R"(
            function RestrictedArea(feature, portrayal, context)
                assert(feature.restriction[1] == 7 and feature.restriction[2] == 1)
                portrayal:AddInstructions('ViewingGroup:26010;DrawingPriority:9')
                portrayal:SimpleLineStyle('solid', 0.64, 'CHMGD')
                portrayal:AddInstructions('LineInstruction:_simple_')
            end
        )"},
        {"LightSectored", R"(
            function LightSectored(feature, portrayal, context)
                for _, characteristic in ipairs(feature.sectorCharacteristics) do
                    for _, sector in ipairs(characteristic.lightSector) do
                        local limit, direction = sector.sectorLimit, sector.directionalCharacter
                        if limit then
                            portrayal:AddInstructions(string.format('Test:%d,%g,%g', sector.colour[1],
                                limit.sectorLimitOne.sectorBearing:ToNumber(), limit.sectorLimitTwo.sectorBearing:ToNumber()))
                        elseif direction then
                            portrayal:AddInstructions(string.format('Test:%d,%g', sector.colour[1], direction.orientation.orientationValue:ToNumber()))
                        end
                    end
                end
                return 27070
            end
        )"},
        {"LateralBuoy", R"(
            function LateralBuoy(feature, portrayal, context)
                portrayal:AddInstructions('ViewingGroup:27010;PointInstruction:BOYLAT' .. feature.colour[1])
                portrayal:AddTextInstruction(GetFeatureName(feature), 26, 24, 27010, 24)
                return 27010
            end
        )"},
    };
    chart::Chart1Patterns patterns;
    patterns.geometry_portrayal = std::make_shared<chart::S101GeometryPortrayal>(catalogue, settings);
    chart::S101GeometryPortrayal rules(catalogue, settings);
    Drawing drawing;
    const auto record = [&](std::string_view type) {
        return static_cast<unsigned>(featureOf(dataset, type) - dataset.features.data() + 1);
    };
    const auto restricted = record("RestrictedArea");
    chart::EncCellLayout layout;
    chart::EncSceneConsumer consumer;
    consumer.triangles = [&](std::span<const chart::ChartVertex> vertices) {
        drawing.boundary += static_cast<std::size_t>(std::ranges::count(vertices, restricted, &chart::ChartVertex::source_record));
    };
    consumer.lines = [](std::span<const chart::ChartVertex>) {};
    consumer.sounding = [](chart::Sounding) {};
    consumer.point = [&](chart::EncPoint point) {
        if (point.s101_type != "LightSectored" && point.s101_type != "LateralBuoy") return;
        drawing.commands[point.s101_type] = rules.commands(point, 1);
        drawing.points.insert_or_assign(point.s101_type, std::move(point));
    };
    chart::read_enc_streamed(chartFile, &layout, &patterns, settings, chart::chartRecords(dataset), workspace, consumer);
    return drawing;
}

void testDrawing(const fs::path& scratch) {
    const auto read = [&](const ChartOptions& options, const char* directory) {
        const auto file = scratch / directory / chartFile;
        testChart(options).write(file);
        return chart::readChartDataset(file);
    };
    const auto chart = read({}, "drawing");
    const auto drawing = draw(chart, scratch, {});
    struct Case { std::string_view type, instruction; };
    constexpr Case cases[]{
        {"LightSectored", "Test:3,350,90.5"},
        {"LightSectored", "Test:4,123"},
        {"LateralBuoy", "PointInstruction:BOYLAT4"},
        {"LateralBuoy", "Green buoy"},
        {"LateralBuoy", "TextPlacement:"},
        {"LateralBuoy", "LocalOffset:10.000,"},
        {"LateralBuoy", "TextAlignHorizontal:Start"},
    };
    for (const auto& [type, instruction] : cases) {
        const auto found = drawing.commands.find(std::string(type));
        require(found != drawing.commands.end(), std::string(type) + " was not drawn");
        require(std::ranges::any_of(found->second, [&](const auto& command) { return command.find(instruction) != command.npos; }),
                std::string(type) + ": missing instruction " + std::string(instruction));
    }
    const auto visibility = chart::classifyPointVisibility(drawing.points.at("LateralBuoy"), 22'000, 5, false);
    require(visibility.source == chart::ScaleSource::s101 && visibility.sourceScale == 45'000, "The buoy lost its scale limit");
    // Native marks at one position may have no link to each other. Only aids still show together.
    for (const std::string_view type : {"LightAllAround", "RadarReflector", "PhysicalAISAidToNavigation"}) {
        for (const bool native : {false, true}) {
            chart::EncPoint mark{0, 0, std::string(chart::s101FeatureAcronym(type)), {}};
            mark.s101_type = type;
            mark.native_s101 = native;
            require(chart::isNavigationAid(chart::classifyPointVisibility(mark, 22'000, 5, false).category) == native,
                    std::string(type) + " has the wrong class");
        }
    }

    // Only the edge between the depth areas stays when the outer ones are masked.
    const auto complete = draw(read({.masked = {}}, "unmasked"), scratch, {}).boundary;
    require(drawing.boundary > 0 && complete == 4 * drawing.boundary, "Masked edges changed the restricted area's boundary: " +
            std::to_string(drawing.boundary) + " of " + std::to_string(complete) + " vertices");
}

// Names and details in the language of the user, then English, then the first one.
void testText() {
    using Fields = std::vector<chart::FeatureAttribute>;
    const Fields record{
        {"restriction", std::vector<std::int64_t>{7, 1}},
        {"communicationChannel", std::vector<std::string>{"[VHF0012]", "[VHF0016]"}},
        {"information[1].language", std::string("deu")}, {"information[1].text", std::string("Vor Einfahrt melden")},
        {"information[2].language", std::string("eng")}, {"information[2].headline", std::string("Entry")},
        {"information[2].text", std::string("Call before entry")},
        {"featureName[1].language", std::string("nld")}, {"featureName[1].name", std::string("Haven")},
        {"featureName[2].language", std::string("fra")}, {"featureName[2].name", std::string("Port")},
        {"scheduleByDayOfWeek.dayOfWeek", std::int64_t{2}}, {"scheduleByDayOfWeek.timeOfDayStart", std::string("08:00")},
    };
    struct Case { std::string_view interface, information, name; };
    constexpr Case cases[]{
        {"de", "information: Vor Einfahrt melden", "Haven"},
        {"fr", "information: headline Entry, Call before entry", "Port"},
        {"en", "information: headline Entry, Call before entry", "Haven"},
        {"ja", "information: headline Entry, Call before entry", "Haven"},
    };
    for (const auto& [interface, information, name] : cases) {
        const auto language = chart::s101Language(interface);
        const std::vector<std::string> expected{
            "restriction: Entry Prohibited, Anchoring Prohibited", "communication channel: [VHF0012], [VHF0016]",
            std::string(information), "feature name: " + std::string(name),
            "schedule by day of week: day of week Monday, time of day start 08:00"};
        const auto lines = chart::describeRecord(record, language);
        std::string text;
        for (const auto& line : lines) text += line + '\n';
        require(lines == expected, "Wrong details in " + std::string(interface) + ":\n" + text);
        require(chart::preferredText(chart::languageTexts(record, "featureName", "name"), language) == name,
                "Wrong name in " + std::string(interface));
    }
}

struct SetFile {
    std::string name;
    std::string bytes;
};

// An exchange set as a folder, or as a ZIP when its path ends so.
void writeExchangeSet(const fs::path& path, const std::vector<SetFile>& files, bool encrypted = false) {
    std::string catalogue = R"(<?xml version="1.0"?><S100XC:S100_ExchangeCatalogue xmlns:S100XC="http://www.iho.int/s100/xc/5.2"><S100XC:datasetDiscoveryMetadata>)";
    for (const auto& file : files) {
        catalogue += "<S100XC:S100_DatasetDiscoveryMetadata><S100XC:fileName>file:/S-101/DATASET_FILES/" + file.name +
                     "</S100XC:fileName><S100XC:compressionFlag>false</S100XC:compressionFlag><S100XC:dataProtection>" +
                     (encrypted ? "true" : "false") + "</S100XC:dataProtection></S100XC:S100_DatasetDiscoveryMetadata>";
    }
    catalogue += "</S100XC:datasetDiscoveryMetadata></S100XC:S100_ExchangeCatalogue>";
    const bool zip = path.extension() == ".zip";
    const auto root = (zip ? "/vsizip/" : "") + path.string() + "/S100_ROOT/";
    const auto write = [&](const std::string& name, const std::string& bytes) {
        if (!zip) fs::create_directories(fs::path(root + name).parent_path());
        const std::unique_ptr<VSILFILE, decltype(&VSIFCloseL)> file(VSIFOpenL((root + name).c_str(), "wb"), VSIFCloseL);
        require(file && VSIFWriteL(bytes.data(), 1, bytes.size(), file.get()) == bytes.size(), "Cannot write " + root + name + ": " + CPLGetLastErrorMsg());
    };
    write("CATALOG.XML", catalogue);
    for (const auto& file : files) write("S-101/DATASET_FILES/" + file.name, file.bytes);
}

void testUpdates(const fs::path& scratch) {
    const auto base = [](std::string edition, std::string issued) {
        return SetFile{chartFile, testChart({.edition = std::move(edition), .issued = std::move(issued)}).bytes()};
    };
    const auto update = [](unsigned number, std::string edition, std::string issued) {
        return SetFile{"101XX00TEST1.00" + std::to_string(number), testUpdate(number, std::move(edition), std::move(issued)).bytes()};
    };
    // Cut near the start, the file does not even say what it is.
    const auto cut = [](SetFile file, std::size_t fortieths) {
        file.bytes.resize(file.bytes.size() * fortieths / 41);
        return file;
    };
    struct Step {
        std::string name;
        std::vector<SetFile> files;
        std::string edition;  // Of the chart in use. Empty when there is none.
        std::string colour;   // Of the buoy, which every update changes.
        std::string problem{};
        bool encrypted{};
    };
    // All steps share one cache, like a chart table over several weeks.
    const std::vector<Step> steps{
        {"update without base", {update(1, "1.1", "20260102")}, "", "", "101XX00TEST1"},
        {"base", {base("1.0", "20260101")}, "1.0", "4"},
        {"first update", {update(1, "1.1", "20260102")}, "1.1", "5"},
        {"gap", {update(3, "1.3", "20260104")}, "1.1", "5", "Update 2 is missing"},
        {"gap closed", {update(2, "1.2", "20260103")}, "1.3", "7"},
        {"corrupt update", {cut(update(4, "1.4", "20260105"), 40)}, "1.3", "7", "damaged"},
        {"old update", {update(4, "1.4", "20250101")}, "1.3", "7", "older than the chart"},
        {"encrypted update", {update(4, "1.4", "20260105")}, "1.3", "7", "Encrypted charts are not supported", true},
        {"reissue", {base("1.4", "20260105")}, "1.4", "4"},
        {"old edition", {base("1.0", "20260101")}, "1.4", "4"},
        {"new edition", {base("2.0", "20260201")}, "2.0", "4"},
        {"unreadable edition", {cut(base("3.0", "20260301"), 2)}, "2.0", "4", "base file is damaged"},
        {"incomplete edition", {cut(base("3.0", "20260301"), 40)}, "2.0", "4", "base file is damaged"},
        {"cancellation", {update(1, "0", "20260401")}, "", "", "cancelled by its producer on 2026-04-01"},
    };
    int number = 0;
    for (const auto& step : steps) {
        ++number;
        const auto set = scratch / ("set" + std::to_string(number) + (number % 2 ? "" : ".zip"));
        writeExchangeSet(set, step.files, step.encrypted);
        const auto found = chart::findLocalCharts(std::array{set}, scratch / "cache");
        std::string messages;
        for (const auto& list : {found.errors, found.warnings}) {
            for (const auto& message : list) messages += message + '\n';
        }
        if (step.edition.empty()) {
            require(found.sources.empty(), step.name + ": a chart is in use");
        } else {
            require(found.sources.size() == 1, step.name + ": no chart. " + messages);
            const auto chart = chart::readChartDataset(found.sources.front());
            const auto edition = chart.metadata.edition + '.' + chart.metadata.update;
            const auto colour = valueOf(featureOf(chart, "LateralBuoy"), "colour");
            require(edition == step.edition && colour == step.colour,
                    step.name + ": expected " + step.edition + " with colour " + step.colour + ", got " + edition + " with " + colour +
                    ". " + messages + chart::s101ChartWarning(chart.metadata));
            messages += chart::s101ChartWarning(chart.metadata);
        }
        requireText(step.name, messages, step.problem);
    }
}

} // namespace

void testS101Charts(const fs::path& scratch) {
    testText();
    const auto file = scratch / chartFile;
    testChart().write(file);
    auto* drivers = GetGDALDriverManager();
    auto* driver = drivers->GetDriverByName("S101");
    if (driver) {
        testOpening(scratch / "opening");
        testRecords(scratch);
        testDrawing(scratch);
        testUpdates(scratch / "updates");
        drivers->DeregisterDriver(driver);
        delete driver; // The manager no longer owns it.
    } else {
        std::cout << "GDAL has no S-101 driver. Only its absence is tested.\n";
    }
    testMissingDriver(file);
}
