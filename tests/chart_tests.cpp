/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "charts/cache.hpp"
#include "scheduler/resource_manager.hpp"
#include "charts/chart_inventory.hpp"
#include "charts/chart_plan.hpp"
#include "charts/cache_pruning.hpp"
#include "charts/dataset_generation.hpp"
#include "charts/inventory_store.hpp"
#include "core/daylight.hpp"
#include "core/navigation.hpp"
#include "enc/catalogue.hpp"
#include "portrayal/osea_water.hpp"
#include "portrayal/buoy_number.hpp"
#include "enc/catalogue_mark_spool.hpp"
#include "enc/enc.hpp"
#include "enc/feature_model.hpp"
#include "enc/light_stroke.hpp"
#include "enc/tile_spool.hpp"
#include "noaa/noaa_catalog.hpp"
#include "noaa/noaa_raster.hpp"
#include "portrayal/chart1_patterns.hpp"
#include "portrayal/point_fields.hpp"
#include "portrayal/portrayal.hpp"
#include "portrayal/portrayal_bundle.hpp"
#include "terrain/terrain_store.hpp"
#include "cache/cache_file.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <future>
#include <iostream>
#include <limits>
#include <memory>
#include <numbers>
#include <random>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include <unistd.h>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/resource.h>
#include <sys/stat.h>

namespace {

namespace fs = std::filesystem;

void expect(bool value, const char* message) {
    if (!value) {
        throw std::runtime_error(message);
    }
}

bool close(double a, double b) {
    return std::abs(a - b) < 1e-7;
}

// The same mark from an S-101 chart, which names its attributes differently.
chart::EncPoint nativeMark(chart::EncPoint point) {
    for (auto& [name, value] : point.attributes) {
        if (name == "SCAMIN") name = "scaleMinimum";
        else if (const auto* attribute = chart::s57Attribute(name)) name = attribute->target;
    }
    point.native_s101 = true;
    return point;
}

void testScaleVisibilityPolicy() {
    expect(chart::buoyNumber("Hudson River Lighted Buoy 07A") == "07A" &&
           chart::buoyNumber("Buoy '12'") == "12" && chart::buoyNumber("3") == "3" &&
           chart::buoyNumber("Upper Bay").empty(), "Incorrect buoy identifier");

    chart::EncPoint caption{.x = 1, .y = 2, .acronym = "NEWOBJ",
        .attributes = {{"ENC_PLACE_CLASS", "FAIRWY"}, {"ENC_PLACE_NAME", "Hudson River Channel"}}};
    const auto identity = [&] { return chart::classifyPointVisibility(caption, 12000, 5, false).feature; };
    const auto channel = identity();
    caption.x += 500;
    ++caption.source_record;
    expect(channel != 0 && identity() == channel, "Repeated channel captions lost their common identity");
    caption.attributes.back().second = "Another Channel";
    expect(identity() != channel, "Distinct fairways shared a caption identity");

    using chart::DeclutterMode;
    using chart::ScaleSource;
    using chart::VisibilityClass;
    using chart::VisibilityRejection;
    using chart::VisibilitySettings;

    chart::EncPoint light{.x = 100, .y = 200, .acronym = "LIGHTS", .attributes = {{"VALNMR", "25"},
        {"LITCHR", "2"}, {"LNAM", "test-light"}}};
    const auto landfall = chart::classifyPointVisibility(light, 100'000, 3, false);
    expect(landfall.category == VisibilityClass::landfall && landfall.fallbackMpp == 500 && landfall.feature != 0,
           "A major marine light lost its regional visibility");
    for (const auto scale : {5'000'000U, 10'000'000U}) {
        auto passage = nativeMark(light);
        passage.attributes.front().second = scale == 5'000'000 ? "18" : "25";
        add(passage, "SCAMIN", std::to_string(scale));
        const double edge = scale * chart::metresPerDisplayPixel;
        const auto official = chart::classifyPointVisibility(passage, 3'000'000, 1, false);
        expect(chart::visibilityDecision(official, edge, {}) == VisibilityRejection::compilationScale,
               "Native ENC compilation limits changed");
        passage.attributes.emplace_back("PORTRAYAL_OSEA", "1");
        for (const auto* component : {"LIGHTS", "LNDMRK", "BUISGL", "BCNLAT", "BCNSPP"}) {
            passage.acronym = component;
            const bool support = passage.acronym != "LIGHTS";
            if (support) {
                const auto ordinary = chart::classifyPointVisibility(passage, 3'000'000, 1, false);
                expect(chart::evaluateVisibility(ordinary, edge, {}).rejected,
                       "A high source scale alone promoted an unrelated OSEA structure");
                passage.attributes.emplace_back("PORTRAYAL_LIGHTHOUSE", "1");
            }
            const auto metadata = chart::classifyPointVisibility(passage, 3'000'000, 1, false);
            expect(!chart::evaluateVisibility(metadata, edge, {}).rejected &&
                   chart::visibilityDecision(metadata, edge + 1, {}, true) == VisibilityRejection::sourceScale,
                   "OSEA lighthouse assembly lost its published SCAMIN");
            if (support) passage.attributes.pop_back();
        }
        passage.acronym = "LIGHTS";
        passage.attributes.emplace_back("PORTRAYAL_RULE_SCALE", "3000000");
        expect(chart::visibilityDecision(chart::classifyPointVisibility(passage, 3'000'000, 1, false), edge, {}) ==
               VisibilityRejection::ruleScale, "A lighthouse bypassed its independent portrayal rule");
    }
    light.attributes.front().second = "2";
    light.attributes.emplace_back("CATLIT", "(2:9,11)");
    const auto marina = chart::classifyPointVisibility(light, 4'000, 5, false);
    expect(marina.category == VisibilityClass::localMark && marina.fallbackMpp == 3 && marina.feature == landfall.feature,
           "A short-range site light was classified as a major aid or changed stable identity");
    expect(chart::visibilityDecision(marina, 3.2, VisibilitySettings{}) == VisibilityRejection::semanticScale &&
           chart::visibilityDecision(marina, 3.2, VisibilitySettings{}, true) == VisibilityRejection::none,
           "Optional visibility hysteresis failed around a semantic limit");
    light.attributes.front().second = "25";
    light.attributes.back() = {"CATLIT", "(2:4,12)"};
    const auto leading = chart::classifyPointVisibility(light, 100'000, 3, false);
    expect(leading.category == VisibilityClass::channelAid && leading.fallbackMpp == 20,
           "An encoded leading light was treated as a landfall light based solely on range");

    const chart::EncPoint lateral{.x = 1, .y = 2, .acronym = "BOYLAT", .attributes = {{"CATLAM", "1"}}};
    const auto detailed = chart::classifyPointVisibility(lateral, 2'000, 5, false);
    const auto inland = chart::classifyPointVisibility(lateral, 2'000, 5, true);
    expect(detailed.fallbackMpp == 5 && inland.fallbackMpp == 8 && inland.compilationMpp > detailed.compilationMpp,
           "Inland lateral navigation marks used the marine harbour fallback");

    for (const auto* area : {"FAIRWY", "ACHARE", "PRCARE"}) {
        const chart::EncPoint named{.x = 1, .y = 2, .acronym = area};
        const auto routing = chart::classifyPointVisibility(named, 12'000, 5, false);
        expect(routing.category == VisibilityClass::routing, "A routeing area lost its visibility class");
        for (const auto* mark : {"BOYLAT", "BCNLAT", "BOYCAR", "BOYSAW", "BOYSPP", "NOTMRK"}) {
            const chart::EncPoint aid{.x = 1, .y = 2, .acronym = mark};
            const auto visibility = chart::classifyPointVisibility(aid, 12'000, 5, false);
            for (const double groundMpp : {0.5, 3.64, 20.0, 499.0, 500.0}) {
                // Local marks are never eligible on regional views.
                if (groundMpp >= 500 && visibility.category == VisibilityClass::localMark) continue;
                expect(chart::visibilityPriority(visibility, groundMpp) > chart::visibilityPriority(routing, groundMpp),
                       "A routeing area or its name outranked a charted aid");
            }
        }
        for (const double groundMpp : {3.64, 1'000.0}) {
            expect(chart::visibilityPriority(routing, groundMpp) >
                       chart::visibilityPriority({.category = VisibilityClass::geographic}, groundMpp) &&
                   chart::visibilityPriority(routing, groundMpp) >
                       chart::visibilityPriority({.category = VisibilityClass::sounding}, groundMpp),
                   "Routeing lost its precedence over place names or soundings");
        }
    }

    const auto mode = [](DeclutterMode value) { return VisibilitySettings{.mode = value}; };
    expect(chart::visibilityDecision(detailed, 4.6, mode(DeclutterMode::standard)) == VisibilityRejection::compilationScale &&
           chart::visibilityDecision(detailed, 4.6, mode(DeclutterMode::full)) == VisibilityRejection::none,
           "Compilation generalization was not optional");
    expect(chart::visibilityDecision(marina, 2, mode(DeclutterMode::overview)) == VisibilityRejection::displayMode,
           "Overview limits did not reduce optional mark detail");
    expect(close(chart::evaluateVisibility(marina, 3.2, VisibilitySettings{}, true).limit, 3.36),
           "The admitted optional feature did not report its active hysteresis ceiling");
    const VisibilitySettings denseOverview{.mode = DeclutterMode::overview, .symbolDensity = 1.5F};
    const auto overviewLimit = chart::evaluateVisibility(marina, 2.8, denseOverview, true);
    expect(overviewLimit.reason() == VisibilityRejection::displayMode && close(overviewLimit.limit, 2.772),
           "Overview diagnostics omitted symbol density, hysteresis, or the overview factor");
    const auto compilationLimit = chart::evaluateVisibility(detailed, 2.6, {.symbolDensity = 0.5F}, true);
    expect(compilationLimit.reason() == VisibilityRejection::compilationScale &&
           close(compilationLimit.limit, detailed.compilationMpp * 0.5 * chart::optionalVisibilityHysteresis),
           "Compilation diagnostics reported a preparation limit instead of the effective ceiling");

    light.attributes.emplace_back("SCAMIN", "19999999");
    const auto s57 = chart::classifyPointVisibility(light, 100'000, 3, false);
    light = nativeMark(light);
    auto s101 = chart::classifyPointVisibility(light, 100'000, 3, false);
    const auto boundary = 19'999'999 * chart::metresPerDisplayPixel;
    expect(s57.source == ScaleSource::s57 && s101.source == ScaleSource::s101 && s101.sourceScale == 19'999'999 &&
           chart::visibilityDecision(s101, boundary, mode(DeclutterMode::full)) == VisibilityRejection::none &&
           chart::visibilityDecision(s101, std::nextafter(boundary, std::numeric_limits<double>::infinity()),
                                     mode(DeclutterMode::full), true) == VisibilityRejection::sourceScale,
           "A valid source scale was rounded or bypassed at the visibility threshold");
    const auto exactSource = chart::evaluateVisibility(s101, boundary, mode(DeclutterMode::full));
    expect(!exactSource.rejected && exactSource.limitKind == VisibilityRejection::sourceScale &&
           exactSource.limit == 19'999'999, "Source visibility diagnostics lost the original scale denominator");
    s101.ruleScale = 10'000;
    expect(chart::visibilityDecision(s101, 3, mode(DeclutterMode::full), true) == VisibilityRejection::ruleScale,
           "Diagnostic mode or hysteresis overrode a rule scale");
    s101.mandatory = true;
    s101.ruleScale = 0;
    s101.ruleOverridesSource = true;
    expect(chart::visibilityDecision(s101, boundary * 2, mode(DeclutterMode::overview)) == VisibilityRejection::none &&
           chart::visibilityPriority(s101, boundary) > chart::visibilityPriority(landfall, boundary),
           "The Display Base exception was hidden by optional generalization");
    light.attributes.back().second = "NaN";
    expect(chart::classifyPointVisibility(light, 100'000, 3, false).source == ScaleSource::none,
           "An invalid producer scale blocked the semantic fallback");

    chart::EncPoint wreck{.x = 10, .y = 20, .acronym = "WRECKS", .attributes = {{"CATWRK", "1"},
        {"VALSOU", "30"}}};
    const auto benign = chart::classifyPointVisibility(wreck, 100'000, 3, false);
    wreck.attributes.emplace_back("QUASOU", "7");
    const auto uncertain = chart::classifyPointVisibility(wreck, 100'000, 3, false);
    wreck.attributes.emplace_back("EXPSOU", "2");
    const auto shoaler = chart::classifyPointVisibility(wreck, 100'000, 3, false);
    expect(benign.category == VisibilityClass::localMark && uncertain.category == VisibilityClass::hazard &&
           shoaler.fallbackMpp > uncertain.fallbackMpp && !uncertain.mandatory,
           "Incomplete or shoal-biased hazard evidence was treated as a verified benign wreck or Display Base feature");
}

void testChartDisplay() {
    using chart::ChartLayer;
    using chart::SoundingUnit;
    chart::ChartDisplay display;
    expect(close(chart::displaySoundingDepth(1.8288, SoundingUnit::feet), 6) &&
           close(chart::displaySoundingDepth(-1.8288, SoundingUnit::fathoms), -1) &&
           close(chart::displaySoundingDepth(1.8288, SoundingUnit::metres), 1.8288),
           "Alternate sounding numerals did not preserve source magnitude and sign");
    expect(chart::depthUnitSuffix(SoundingUnit::metres) == "m" && chart::depthUnitSuffix(SoundingUnit::any) == "m" &&
           chart::depthUnitSuffix(SoundingUnit::feet) == "ft" && chart::depthUnitSuffix(SoundingUnit::fathoms) == "fm",
           "Depth unit suffix did not match the converted value");
    expect(display.shows(ChartLayer::soundings, SoundingUnit::metres) &&
           !display.shows(ChartLayer::soundings, SoundingUnit::feet),
           "Default display included alternate sounding numerals");
    display.soundingUnit = SoundingUnit::feet;
    expect(display.shows(ChartLayer::symbols, SoundingUnit::any) &&
           display.shows(ChartLayer::symbols, SoundingUnit::feet) &&
           !display.shows(ChartLayer::symbols, SoundingUnit::metres) &&
           !display.shows(ChartLayer::symbols, SoundingUnit::fathoms),
           "Depth units must select only the matching annotation while retaining ordinary symbols");
    display.layers &= ~chart::layerBit(ChartLayer::soundings);
    expect(!display.inspecting() && !display.shows(ChartLayer::soundings, SoundingUnit::feet) &&
           display.shows(ChartLayer::contours, SoundingUnit::any) &&
           display.shows(ChartLayer::symbols, SoundingUnit::feet),
           "Hiding free-standing soundings also hid other chart annotations");
    display.layers = chart::layerBit(ChartLayer::soundings);
    expect(display.inspecting() && display.shows(ChartLayer::soundings, SoundingUnit::feet) &&
           !display.shows(ChartLayer::soundings, SoundingUnit::metres) && !display.shows(ChartLayer::symbols) &&
           !display.shows(ChartLayer::areas), "Sounding isolation showed another layer or unit");
}

void testBasicDepthAnnotations(const fs::path& directory) {
    using chart::ChartLayer;
    using chart::SoundingUnit;
    chart::ChartDataset fixture;
    fixture.metadata.compilationScale = 14'000;
    fixture.metadata.usageBand = 5;
    const auto feature = [&](std::string_view type, chart::FeatureBounds bounds, std::uint32_t geometryType)
        -> chart::ChartFeature& {
        auto& record = fixture.features.emplace_back();
        record.sourceId = std::to_string(fixture.features.size());
        record.sourceType = type;
        record.bounds = bounds;
        record.geometry = {1, static_cast<std::uint8_t>(geometryType),
                           static_cast<std::uint8_t>(geometryType >> 8), 0, 0};
        return record;
    };
    // Write the coordinates of the synthetic ISO WKB point and line records.
    const auto coordinate = [](chart::ChartFeature& record, double value) {
        const auto bits = std::bit_cast<std::uint64_t>(value);
        for (unsigned shift = 0; shift < 64; shift += 8) {
            record.geometry.push_back(static_cast<std::uint8_t>(bits >> shift));
        }
    };
    auto& wreck = feature("WRECKS", {-71, 42, -71, 42}, 1);
    wreck.sourceAttributes.push_back({"VALSOU", 7.3152});
    coordinate(wreck, -71);
    coordinate(wreck, 42);
    auto& contour = feature("DEPCNT", {-71, 42.01, -70.99, 42.01}, 2);
    contour.sourceAttributes.push_back({"VALDCO", 10.0});
    contour.geometry.insert(contour.geometry.end(), {11, 0, 0, 0});
    for (unsigned point = 0; point <= 10; ++point) {
        coordinate(contour, -71.0 + point * 0.001);
        coordinate(contour, 42.01);
    }
    auto& sounding = feature("SOUNDG", {-71, 42.02, -71, 42.02}, 1001);
    sounding.sourceAttributes.push_back({"EXPSOU", std::int64_t{2}});
    coordinate(sounding, -71);
    coordinate(sounding, 42.02);
    coordinate(sounding, 5.0);

    using Glyph = std::vector<std::pair<float, float>>;
    std::array<std::array<Glyph, 3>, 3> numerals;
    bool wreckSymbol = false;
    bool contourLine = false;
    std::optional<std::uint32_t> soundingColour;
    chart::PortrayalSettings settings;
    settings.safety_depth = 8;
    settings.safety_contour = 8;
    const auto compiled = chart::compileEnc(directory / "TESTDEPTH.000", chart::chartRecords(fixture),
        [&](const chart::Tile& tile) {
            for (const auto& range : tile.featureRanges) {
                if (tile.soundingUnit == SoundingUnit::any) {
                    wreckSymbol |= range.record == 1 && tile.layer == ChartLayer::symbols;
                    contourLine |= range.record == 2 && tile.layer == ChartLayer::contours;
                    continue;
                }
                const auto expectedLayer = range.record == 3 ? ChartLayer::soundings : ChartLayer::symbols;
                expect(tile.layer == expectedLayer, "A depth label moved out of its chart layer");
                auto& glyph = numerals.at(range.record - 1).at(static_cast<unsigned>(tile.soundingUnit));
                for (std::uint32_t index = range.firstVertex; index < range.firstVertex + range.vertexCount; ++index) {
                    const auto& vertex = tile.vertices[index];
                    glyph.emplace_back(vertex.offsetX, vertex.offsetY);
                }
                if (range.record == 3) {
                    expect(range.soundingDepth == 5.0F, "Changing the sounding display units changed the picked depth");
                    const auto layout = std::ranges::find(tile.layoutRanges, range.firstVertex,
                                                          &chart::LayoutRange::firstVertex);
                    expect(layout != tile.layoutRanges.end() && layout->visibility.isolatedSounding &&
                           layout->rank == range.soundingDepth,
                           "An isolated shoal must retain its measured depth as the sounding rank");
                    const auto rgb = tile.vertices[range.firstVertex].rgba & 0x00FFFFFFU;
                    expect(rgb == soundingColour.value_or(rgb), "Changing display units changed the safety colour");
                    soundingColour = rgb;
                }
            }
        }, directory, {}, settings);

    expect(wreckSymbol && contourLine, "Depth labels replaced unit-independent wreck or contour geometry");
    expect(compiled.safetyPortrayal && compiled.safetyPortrayal->effectiveContour == 10.0,
           "Display conversion changed the selected safety contour");
    for (const auto& [metres, feet, fathoms] : numerals) {
        expect(!metres.empty() && !feet.empty() && !fathoms.empty() &&
               metres != feet && feet != fathoms && fathoms != metres,
               "Basic wreck, contour, and sounding labels must each have three distinct portrayals");
    }
}

void testNavigation() {
    chart::Navigation navigation;
    navigation.fit({-4000, -2000, 4000, 2000}, {1000, 500});
    const chart::Point original{720, 150};
    const auto expected = navigation.worldAt(original);
    navigation.zoom(0.5, original);
    auto actual = navigation.worldAt(original);
    expect(close(expected.x, actual.x) && close(expected.y, actual.y), "Mouse zoom moved its anchor");

    const chart::Point destination{580, 360};
    navigation.transform(1.4, original, destination);
    actual = navigation.worldAt(destination);
    expect(close(expected.x, actual.x) && close(expected.y, actual.y), "Pinch moved its anchor");

    navigation.pan({-100, 40});
    actual = navigation.worldAt({destination.x - 100, destination.y + 40});
    expect(close(expected.x, actual.x) && close(expected.y, actual.y), "Drag moved its anchor");

    const chart::Chart east{"east", {chart::worldWidth * 0.5 - 100.0, -50.0,
                                       chart::worldWidth * 0.5 - 10.0, 50.0}, 0, 0, {}};
    const chart::Chart west{"west", {-chart::worldWidth * 0.5 + 10.0, -50.0,
                                       -chart::worldWidth * 0.5 + 100.0, 50.0}, 0, 0, {}};
    const std::array cellBounds{east.bounds, west.bounds};
    const auto bounds = chart::combinedBounds(cellBounds);
    expect(close(bounds.east - bounds.west, 200.0), "Initial extent crossed the long way around the world");
    navigation.fit(bounds, {500, 200});
    expect(close(std::abs(navigation.view().center.x), chart::worldWidth * 0.5), "Wrong dateline center");
}

void testDaylight() {
    using namespace std::chrono;
    const auto sun = [](year_month_day date, minutes time) { return chart::subsolarPoint(sys_days{date} + time); };
    const auto near = [](chart::GeoPoint actual, double longitude, double latitude) {
        return std::abs(std::remainder(actual.longitude - longitude, 360)) < 0.05 &&
               std::abs(actual.latitude - latitude) < 0.02;
    };
    // Solstices and an equinox, then the extremes of the equation of time. The
    // positions come from Astropy.
    expect(std::abs(sun(2024y / March / 20, 3h + 6min).latitude) < 0.02 &&
           std::abs(sun(2026y / June / 21, 8h + 25min).latitude - 23.436) < 0.02 &&
           std::abs(sun(2026y / December / 21, 20h + 50min).latitude + 23.436) < 0.02,
           "The sun has the wrong declination");
    expect(near(sun(2026y / February / 11, 12h), 3.54, -13.93) && near(sun(2026y / November / 3, 12h), -4.11, -15.15) &&
           near(sun(2026y / November / 3, 0min), 175.89, -14.99), "The sun is over the wrong meridian");

    // The shadow is complete at the zoom limit in every orientation.
    const chart::Point viewport{1280, 800};
    for (const auto& [rotation, tilt] : {std::pair{0.0, 0.0}, {30.0, 0.0}, {0.0, 60.0}}) {
        chart::Navigation navigation;
        navigation.restore({{0, 0}, 1e9, rotation, tilt}, viewport);
        expect(close(chart::nightShadowStrength(navigation.view(), viewport), 1), "The widest view needs the full shadow");
        double previous = 1;
        while (chart::usesWorldOverview(navigation.view(), viewport)) {
            const auto strength = chart::nightShadowStrength(navigation.view(), viewport);
            expect(strength > 0 && strength <= previous, "The shadow should fade while zooming in");
            previous = strength;
            navigation.zoom(0.99, {640, 400});
        }
        expect(previous < 0.05, "The shadow should not vanish at once");
        expect(chart::nightShadowStrength(navigation.view(), viewport) == 0, "The shadow reached a regional view");
    }
}

void testOrientation() {
    const chart::Point viewport{1000, 500};
    const chart::View world{{0, 0}, chart::worldWidth / 1800.0};
    auto rotatedWorld = world;
    rotatedWorld.rotation = 45;
    expect(chart::usesWorldOverview(world, viewport) && chart::usesWorldOverview(rotatedWorld, viewport),
           "Rotating the world view changed the overview scale");
    rotatedWorld.metersPerPixel *= 0.5;
    expect(!chart::usesWorldOverview(rotatedWorld, viewport),
           "The regional view did not restore chart presentation");

    chart::Navigation navigation;
    navigation.restore({{0, 0}, 1, 90, 60}, viewport);
    const auto right = navigation.worldAt({600, 250});
    const auto down = navigation.worldAt({500, 300});
    expect(close(right.x, 0) && close(right.y, 100), "Clockwise rotation did not turn north to the right");
    expect(close(down.x, 100) && close(down.y, 0), "Tilt did not compress the rotated vertical axis");

    const auto bounds = chart::viewportBounds(navigation.view(), viewport);
    expect(close(bounds.west, -500) && close(bounds.east, 500) &&
           close(bounds.south, -500) && close(bounds.north, 500),
           "The visible bounds did not account for rotation and tilt");

    const chart::Point anchor{690, 340};
    const chart::Point destination{235, 110};
    const auto anchored = navigation.worldAt(anchor);
    navigation.orient(125, -35, anchor);
    auto actual = navigation.worldAt(anchor);
    expect(close(actual.x, anchored.x) && close(actual.y, anchored.y), "Orientation moved its anchor");
    navigation.transform(0.5, anchor, destination, -80, 100);
    actual = navigation.worldAt(destination);
    expect(close(actual.x, anchored.x) && close(actual.y, anchored.y),
           "A simultaneous drag, zoom, and reorientation moved its anchor");
    expect(close(navigation.view().rotation, 135) && close(navigation.view().tilt, 80),
           "Rotation did not wrap or tilt did not clamp");

    navigation.restore({{0, 0}, 1, 0, 80}, viewport);
    const auto steepBounds = chart::viewportBounds(navigation.view(), viewport);
    const auto lowerEdge = navigation.worldAt({viewport.x * 0.5, viewport.y});
    expect(close(steepBounds.west, -500) && close(steepBounds.east, 500) &&
           close(steepBounds.south, lowerEdge.y) && steepBounds.south < -1000 &&
           close(steepBounds.north, -lowerEdge.y), "The 80-degree footprint omitted visible terrain");

    navigation.restore({chart::mercator(179.9, 42), 250, 25, 50}, viewport);
    const auto noaa = chart::noaaViewport(navigation.view(), viewport);
    expect(noaa.area.west > noaa.area.east, "The oriented NOAA viewport lost its antimeridian crossing");
    for (const auto& corner : {chart::Point{0, 0}, chart::Point{viewport.x, 0},
                               chart::Point{0, viewport.y}, viewport}) {
        const auto world = navigation.worldAt(corner);
        const double longitude = std::remainder(world.x * (360.0 / chart::worldWidth), 360.0);
        const double latitude = std::atan(std::sinh(world.y * (2.0 * std::numbers::pi / chart::worldWidth))) *
                                (180.0 / std::numbers::pi);
        constexpr double tolerance = 1e-7;
        expect((longitude >= noaa.area.west - tolerance || longitude <= noaa.area.east + tolerance) &&
               latitude >= noaa.area.south - tolerance && latitude <= noaa.area.north + tolerance,
               "The oriented NOAA viewport omitted a visible corner");
    }
    navigation.restore({{0, 0}, 1, 0, 0}, viewport);
    const auto usual = chart::noaaViewport(navigation.view(), viewport);
    const auto enlarged = chart::noaaViewport(navigation.view(), viewport, 4 * chart::chartSymbolMarginPixels);
    expect(close(usual.meshViewport->required.west - enlarged.meshViewport->required.west, 3 * chart::chartSymbolMarginPixels) &&
           enlarged.area.west == usual.area.west && enlarged.meshViewport->rasterRequired == usual.meshViewport->rasterRequired,
           "Chart pages leave out enlarged symbols beyond the edge");
}

void testReliefTiltHysteresis() {
    const chart::Point viewport{1000, 600};
    const chart::Point center{500, 300};
    chart::Navigation navigation;
    navigation.restore({{0, 0}, 10, 0, 59}, viewport);
    expect(!chart::usesRelief(navigation.view()), "A fresh view entered relief below the entry threshold");
    navigation.orient(0, 1, center);
    expect(!chart::usesRelief(navigation.view()), "Relief entered at the 60-degree threshold");
    navigation.orient(0, 1, center);
    expect(chart::usesRelief(navigation.view()), "Relief did not enter above 60 degrees");

    navigation.transform(0.5, center, {540, 320}, 10, -2);
    expect(close(navigation.view().tilt, 59) && chart::usesRelief(navigation.view()),
           "Tilt jitter and a combined navigation gesture dropped visible relief");
    expect(chart::displayedSize(navigation.view(), viewport).y > viewport.y,
           "The retained relief view lost its terrain coverage margin");
    navigation.orient(10, 1, center);
    navigation.orient(-10, -1, center);
    expect(chart::usesRelief(navigation.view()), "Reversing tilt in the hysteresis band dropped relief");
    navigation.orient(0, -1, center);
    expect(!chart::usesRelief(navigation.view()), "Relief persisted at the 58-degree exit threshold");
    navigation.orient(0, 1, center);
    expect(!chart::usesRelief(navigation.view()), "Relief re-entered before crossing the entry threshold");

    navigation.orient(0, 2, center);
    navigation.orient(0, -2, center);
    navigation.setReliefEnabled(false);
    expect(!chart::usesRelief(navigation.view()), "Disabling relief did not clear the hysteresis state");
    navigation.setReliefEnabled(true);
    expect(!chart::usesRelief(navigation.view()), "Enabling relief reused a cleared hysteresis state");

    navigation.orient(0, 2, center);
    navigation.fit({-4000, -2000, 4000, 2000}, viewport, 0.88, 0, 59);
    expect(!chart::usesRelief(navigation.view()), "Fitting a new view reused relief from the old view");
}

void testReliefDisabled() {
    const chart::Point viewport{1000, 600};
    const chart::Point anchor{720, 190};
    const chart::Point destination{360, 410};
    chart::Navigation navigation;
    navigation.restore({{0, 0}, 10, 25, 75}, viewport);
    expect(chart::usesRelief(navigation.view()), "Default navigation disabled relief");

    navigation.setReliefEnabled(false);
    expect(close(navigation.view().tilt, chart::reliefTiltThreshold) && !chart::usesRelief(navigation.view()),
           "Disabling relief did not clamp the existing steep view");
    const auto before = navigation.worldAt(anchor);
    navigation.transform(0.5, anchor, destination, 15, 100);
    const auto after = navigation.worldAt(destination);
    expect(close(before.x, after.x) && close(before.y, after.y) &&
           close(navigation.view().rotation, 40) && close(navigation.view().metersPerPixel, 5),
           "The relief limit interrupted anchored pan, zoom or rotation");
    expect(close(navigation.view().tilt, chart::reliefTiltThreshold) && !chart::usesRelief(navigation.view()),
           "A combined touch gesture bypassed the relief limit");

    navigation.orient(0, -25, anchor);
    expect(close(navigation.view().tilt, 35), "Disabling relief also disabled ordinary chart tilt");
    navigation.orient(0, 100, anchor);
    expect(close(navigation.view().tilt, chart::reliefTiltThreshold),
           "Keyboard or drag orientation bypassed the relief limit");
    navigation.fit({-4000, -2000, 4000, 2000}, viewport, 0.88, -30, 80);
    expect(close(navigation.view().tilt, chart::reliefTiltThreshold) &&
           close(navigation.view().rotation, -30), "Initial or home fit bypassed the relief limit");
    navigation.restore({{0, 0}, 10, 90, 80}, viewport);
    navigation.setViewport({640, 480});
    expect(close(navigation.view().tilt, chart::reliefTiltThreshold) && !chart::usesRelief(navigation.view()),
           "Restoring a session or resizing bypassed the relief limit");
    navigation.orient(-90, -80, anchor);
    expect(close(navigation.view().tilt, 0) && close(navigation.view().rotation, 0),
           "Resetting the camera did not preserve level north-up mode");

    navigation.setReliefEnabled(true);
    navigation.orient(0, 100, anchor);
    expect(close(navigation.view().tilt, chart::maximumViewTilt) && chart::usesRelief(navigation.view()),
           "Re-enabling relief did not restore the usual maximum tilt");
}

void testNoaaArea(const fs::path& root) {
    const auto wrapped = chart::parseNoaaArea("170,51,-170,55");
    expect(wrapped.west == 170 && wrapped.east == -170, "Area parsing lost the dateline");
    for (const auto* invalid : {"-71,42,42", "-71,42,-70,42", "181,40,-70,42", "-71,42,-70,43,7"}) {
        bool rejected = false;
        try {
            (void)chart::parseNoaaArea(invalid);
        } catch (const std::invalid_argument&) {
            rejected = true;
        }
        expect(rejected, "Accepted malformed NOAA chart area");
    }

    fs::create_directories(root / "noaa");
    {
        std::ofstream catalog(root / "noaa" / "catalog-v1.txt");
        catalog << "NOAA-ENC-COVERAGE-1 5\n"
                << "US5TESTA 175 53 178 54\n"
                << "US2TESTA 173 51 181 55\n"
                << "US5TESTA -179 52 -176 54\n"
                << "US5TESTB -175 52 -171 54\n"
                << "US5TESTC -155 51 -150 55\n";
    }
    const auto cells = chart::noaaCellsForArea(wrapped, root, false, true);
    expect(cells == std::vector<std::string>{"US2TESTA", "US5TESTA", "US5TESTB"},
        "Area selection missed dateline coverage, duplicate removal, or chart ordering");
}

void testLocalViewportInventory(const fs::path& root) {
    std::vector<chart::ChartInventoryCell> cells;
    cells.reserve(360);
    for (int index = 0; index < 360; ++index) {
        const double west = index - 180.0;
        auto name = std::to_string(index);
        chart::ChartInventoryCell cell;
        cell.cell = name;
        cell.source = root / "exchange.zip";
        cell.member = name + ".000";
        cell.usageBand = 4;
        cell.coverage.push_back({west, -0.5, west + 1, 0.5});
        cells.push_back(std::move(cell));
    }
    const auto selected = [&](chart::NoaaArea area) {
        const chart::NoaaViewport view{area, 4, {}, {}};
        return chart::chartCellsForViewportAndNearby(view, cells, root, false, false, true, {}, 0);
    };
    expect(selected({12.3, -0.2, 12.8, 0.2}).visible == std::vector{cells[192].id()},
           "Paging an offline exchange set must activate only the visible member");
    const auto crossing = selected({179.2, -0.2, -179.2, 0.2}).visible;
    expect(crossing.size() == 2 && std::ranges::find(crossing, cells.front().id()) != crossing.end() &&
               std::ranges::find(crossing, cells.back().id()) != crossing.end(),
           "Local exchange-set paging must preserve the antimeridian and drop the old viewport");
}

void testNoaaPrefetch(const fs::path& root) {
    const auto downloads = root / "noaa";
    fs::create_directories(downloads);
    {
        std::ofstream catalog(downloads / "catalog-v1.txt");
        catalog << "NOAA-ENC-COVERAGE-1 14\n"
                << "US1OVERV -180 -85 180 85\n"
                << "US5VISIB -70.1 41.9 -69.9 42.1\n"
                << "US5NEARV -71 42.06 -70.05 42.14\n"
                << "US5CENVA -70.02 42.089 -69.98 42.1\n"
                << "US6LOCAL -70.01 42.03 -69.99 42.04\n"
                << "US5BROAD -72 42.3 -50 42.6\n"
                << "US5NEARA -70.02 42.4 -69.98 42.5\n"
                << "US5NEARB -70.02 42.4 -69.98 42.5\n"
                << "US5NEARA -70.02 43.4 -69.98 43.5\n"
                << "US5EDGEA -70.02 45.3 -69.98 45.4\n"
                << "US5FARAA -70.02 45.36 -69.98 45.5\n"
                << "US5WRAPD -173 80.05 -172 80.1\n"
                << "US5WRAPE 175 81 176 81.1\n"
                << "US5WRAPF -152 80.2 -151 80.5\n";
    }
    const chart::NoaaViewport harbor{{-70.1, 41.9, -69.9, 42.1}, 5};
    const auto selected = chart::noaaCellsForViewportAndNearby(harbor, root, false, false);
    expect(selected.visible == std::vector<std::string>{"US1OVERV", "US5VISIB", "US5NEARV", "US5CENVA"},
        "Visible cells were not selected by usage band and nearest coverage");
    expect(selected.nearby == std::vector<std::string>{"US6LOCAL", "US5BROAD", "US5NEARA", "US5NEARB", "US5EDGEA"},
        "Nearby cells missed the 200 NM radius, nearest coverage order, or duplicate removal");

    const auto center = chart::mercator(179.9, 80.0);
    const auto world = chart::noaaViewport({center, chart::worldWidth / 1000}, {1000, 600});
    expect(world.area.west == -180.0 && world.area.east == 180.0, "Expected a whole-world viewport");
    const auto wrapped = chart::noaaCellsForViewportAndNearby(world, root, false, false);
    expect(wrapped.nearby == std::vector<std::string>{"US5WRAPE", "US5WRAPD"},
        "Nearby cells missed the actual viewport center or high-latitude antimeridian coverage");

    for (const auto* cell : {"US1OVERV", "US5VISIB", "US5BROAD", "US5EDGEA"}) {
        std::ofstream archive(downloads / (std::string(cell) + ".zip"));
    }
    const auto offline = chart::noaaCellsForViewportAndNearby(harbor, root, false, true);
    expect(offline.visible == std::vector<std::string>{"US1OVERV", "US5VISIB"} &&
            offline.nearby == std::vector<std::string>{"US5BROAD", "US5EDGEA"},
        "Offline selection included cells without cached ZIPs");
}

void testInteractiveRanking(const fs::path& root) {
    using namespace chart;
    fs::create_directories(root / "noaa");
    std::ofstream(root / "noaa" / "catalog-v1.txt") << "NOAA-ENC-COVERAGE-1 7\n"
        "US2COAST 0.65 -1 1 1\n"
        "US4FOCUS -0.1 -0.1 0.1 0.1\n"
        "US4WESTA -1.3 -0.2 -1.1 0.2\n"
        "US4EASTA 1.2 -0.2 1.3 0.2\n"
        "US4EASTB 2.1 -0.2 2.3 0.2\n"
        "US5FOCUS -0.05 -0.05 0.05 0.05\n"
        "US6FOCUS -0.05 -0.05 0.05 0.05\n";
    const ChartViewport view{{-1, -1, 1, 1}, 4, std::pair{0., 0.}, View{mercator(0, 0), 220}};
    const auto pan = noaaCellsForViewportAndNearby(view, root, false, false, {}, 200, {.east = 1});
    expect(pan.visible == std::vector<std::string>{"US2COAST", "US4FOCUS"} &&
           noaaCellsForViewport(view, root, false, false) == pan.visible,
           "A central detailed chart must not displace visible coarse coverage on startup or pan");
    expect(pan.nearby == std::vector<std::string>{"US5FOCUS", "US6FOCUS", "US4EASTA", "US4WESTA", "US4EASTB"},
           "Favor the leading pan edge within the nearest ring, then expand outward");
    const auto cells = [](unsigned band) {
        ChartInventoryCell cell;
        cell.cell = std::to_string(band);
        cell.provider = ChartProvider::elwis;
        cell.coverage = {{-0.1, -0.1, 0.1, 0.1}};
        cell.compilationScale = band == 3 ? 350000 : band == 4 ? 90000 : 22000;
        return cell;
    };
    const std::array adjacent{cells(3), cells(4), cells(5)};
    expect(rankChartReadAhead(view, adjacent, 50, {.zoom = 1}, {}).front() == "elwis:5" &&
           rankChartReadAhead(view, adjacent, 50, {.zoom = -1}, {}).front() == "elwis:3" &&
           rankChartReadAhead(view, adjacent, 0, {}, {}).empty(),
           "Zero-distance zoom predictions must distinguish scales and honor disabled prefetch");
}

void testTinyDownloadRadius(const fs::path& root) {
    fs::create_directories(root / "noaa");
    std::ofstream(root / "noaa" / "catalog-v1.txt") << "NOAA-ENC-COVERAGE-1 3\n"
        "US5TESTA -70.1 45.9 -69.9 46.1\n"
        "US5TESTB -69.99999995 45.9 -69.9 46.1\n"
        "US5TESTC -69.9999995 45.9 -69.9 46.1\n";
    const auto selected = chart::chartCellsWithinRadius({-70, 46}, 0.00001, {}, root, true, false, true);
    expect(selected == std::vector<std::string>{"US5TESTA", "US5TESTB"},
           "A tiny download radius must include the containing chart and distinguish nearby chart edges");
}

void testOfflineCoverage(const fs::path& root) {
    const auto downloads = root / "noaa";
    fs::create_directories(downloads);
    {
        std::ofstream catalog(downloads / "catalog-v1.txt");
        catalog << "NOAA-ENC-COVERAGE-1 5\n"
                << "US3WESTA 179 -1 180 0\n"
                << "US4WESTB 179 0 180 1\n"
                << "US5WESTC 179.2 -0.5 179.8 0.5\n"
                << "US5EASTA -180 -1 -179 1\n"
                << "US6EASTB -179.8 -0.8 -179.2 0.8\n";
    }
    for (const auto* cell : {"US3WESTA", "US4WESTB", "US5WESTC", "US5EASTA", "US6EASTB"}) {
        std::ofstream archive(downloads / (std::string(cell) + ".zip"));
    }
    const chart::NoaaViewport viewport{{179, -1, -179, 1}, 4};
    // Online and offline fill the same gap with the same finer chart.
    const std::vector<std::string> covered{"US3WESTA", "US4WESTB", "US5EASTA"};
    expect(chart::noaaCellsForViewport(viewport, root, false, false) == covered,
           "Online coverage missed the finer chart that is the only coverage of a gap");
    expect(chart::noaaCellsForViewport(viewport, root, false, true) == covered,
           "Offline coverage missed a cached gap or loaded a redundant detail cell");
    expect(chart::noaaCellsForViewportAndNearby(viewport, root, false, true).visible == covered,
           "Offline viewport tracking lost the cached gap across the antimeridian");
}

void testNoaaSession(const fs::path& root) {
    expect(!chart::readNoaaSession(root), "A missing NOAA session should fall back to normal startup");
    const chart::NoaaSession source{{{-7900000.123456789, 5200000.987654321}, 3.141592653589793,
                                    -64.5, 80},
                                    {"US5BOSCD", "US5BOSCE"}};
    chart::writeNoaaSession(root, source);
    const auto restored = chart::readNoaaSession(root);
    expect(restored && restored->view.center.x == source.view.center.x &&
           restored->view.center.y == source.view.center.y &&
           restored->view.metersPerPixel == source.view.metersPerPixel &&
           restored->view.rotation == source.view.rotation && restored->view.tilt == source.view.tilt &&
           restored->cells == source.cells,
           "The cached NOAA session changed the viewport or chart IDs");
    std::ofstream(root / "last-noaa-view", std::ios::app) << "unexpected-data\n";
    expect(!chart::readNoaaSession(root), "Accepted a malformed NOAA session");
    std::ofstream(root / "last-noaa-view") << "NOAA-INTERACTIVE-VIEW-1\n-7900000 5200000 3 1\nUS5BOSCD\n";
    expect(!chart::readNoaaSession(root), "Accepted an unsupported NOAA session format");

    chart::writeNoaaSession(root, {source.view, {}});
    const auto inland = chart::readNoaaSession(root);
    expect(inland && inland->cells.empty() && inland->view.metersPerPixel == source.view.metersPerPixel,
           "An inland view without NOAA chart IDs could not be restored");
}

void flipCacheByte(const fs::path& path, std::streamoff offset, std::ios::seekdir base = std::ios::beg) {
    std::fstream file(path, std::ios::binary | std::ios::in | std::ios::out);
    file.seekg(offset, base);
    const auto value = file.get();
    expect(value != std::char_traits<char>::eof(), "Could not read the cache byte to corrupt");
    file.seekp(offset, base);
    file.put(static_cast<char>(value ^ 1));
    file.close();
    expect(static_cast<bool>(file), "Could not corrupt cache fixture");
}

void testMeshPaging(const fs::path& path) {
    const auto makeTile = [](double x, std::uint32_t order, std::size_t triangles) {
        chart::Tile tile{.origin = {x, 0}, .bounds = {x, 0, x + 10, 10}, .order = order, .vertices = {}};
        for (std::size_t i = 0; i < triangles; ++i) {
            tile.vertices.push_back({0, 0});
            tile.vertices.push_back({10, 0});
            tile.vertices.push_back({0, 10});
        }
        return tile;
    };
    const auto chartBounds = chart::Bounds{0, 0, 310, 10};
    chart::Chart source{.name = "US5CACH\xc3\x89", .bounds = chartBounds, .tiles = {
        makeTile(0, chart::coverageTileOrder, 1), makeTile(0, 1, 200), makeTile(100, 1, 200),
        makeTile(200, 1, 200), makeTile(300, chart::coverageTileOrder, 1), makeTile(300, 1, 200)}};
    for (std::size_t i = 0; i < source.tiles.size(); ++i) {
        source.tiles[i].markFeature(static_cast<std::uint32_t>(i + 1), 0);
    }
    chart::writeCache(path, source);
    constexpr std::size_t budget = 4 * 1024;
    bool limited = false;
    try {
        static_cast<void>(chart::readCache(path, nullptr, {}, {.residentLimit = budget}));
    } catch (const chart::ChartPageTooLarge&) {
        limited = true;
    }
    expect(limited, "The fixture must exceed the cell's residency budget");
    chart::ResourceManager resources({2 * 1024 * 1024, 1024 * 1024, 0, 0});
    const chart::Bounds west{-5, -5, 15, 15};
    const chart::Bounds east{295, -5, 315, 15};
    const chart::Bounds gap{95, -5, 115, 15};
    {
        auto busy = resources.tryReserve(chart::ResourceKind::preparation, 768 * 1024);
        expect(busy.has_value(), "Cannot hold the decoder workspace for the page retry test");
        bool deferred = false;
        try {
            static_cast<void>(chart::readCache(path, &resources, {}, {.region = west, .residentLimit = budget}));
        } catch (const chart::ChartPageTooLarge&) {
            throw std::runtime_error("A busy decoder must not permanently downgrade a visible chart");
        } catch (const chart::ResourcePressure&) {
            deferred = true;
        }
        expect(deferred, "A competing preparation should temporarily block the viewport read");
    }
    chart::ChartCacheReadStatistics wholeRead{};
    const auto whole = chart::readCache(path, nullptr, {}, {.statistics = &wholeRead});
    expect(whole.tiles.size() == source.tiles.size() && !whole.meshPage &&
           wholeRead.tileFramesRead == source.tiles.size(), "A complete read must verify every tile frame");
    {
        chart::ChartCacheReadStatistics metadataRead{};
        const auto metadata = chart::readCache(path, &resources, {},
            {.residentLimit = 1024, .statistics = &metadataRead, .metadataOnly = true});
        expect(metadata.tiles.empty() && metadata.geometryCounts && metadata.geometryCounts->tiles == 6 &&
               metadata.geometryCounts->triangles == 802 && metadataRead.compressedBytesRead == 0,
               "Cache preparation must be able to report geometry counts without loading tiles");
    }
    {
        chart::ChartCacheReadStatistics stats{};
        const chart::Bounds region{-5, -5, 85, 15};
        const auto wide = chart::readCache(path, &resources, {},
            {.region = region, .statistics = &stats, .panMarginBytes = 64 * 1024});
        expect(wide.meshPage && wide.meshPage->region.contains(gap) && stats.tileFramesRead == 3,
               "A spare pan margin should include the next tile without loading the whole cell");
        const auto strict = chart::readCache(path, &resources, {},
            {.region = region, .statistics = &stats, .panMarginBytes = 1});
        expect(strict.meshPage && strict.meshPage->region == region && stats.tileFramesRead == 2,
               "Reject a costly margin before decompressing it or promising its coverage");
    }
    {
        chart::ChartCacheReadStatistics pageRead{};
        const auto first = chart::readCache(path, &resources, {},
            {.region = west, .residentLimit = budget, .statistics = &pageRead});
        expect(first.name == source.name && first.bounds == chartBounds && first.meshPage && first.tiles.size() == 2,
               "The viewport must retain all intersecting buffers without retaining the cell");
        expect(pageRead.tileFramesRead == 2 && pageRead.compressedBytesRead > 0 &&
               pageRead.compressedBytesRead < wholeRead.compressedBytesRead,
               "The viewport should read only its intersecting frames");
        expect(first.tiles.back().vertices.size() == 600 && first.tiles.back().vertices[2].y == 10,
               "Paging changed visible mesh geometry");
        expect(first.tiles.front().featureRanges.size() == 1 && first.tiles.front().featureRanges.front().record == 1 &&
               first.tiles.back().featureRanges.size() == 1 && first.tiles.back().featureRanges.front().record == 2,
               "A page must retain the selected geometry's source record ordinals");
        const auto expectedBytes = sizeof(chart::Chart) + first.name.size() +
            first.tiles.capacity() * sizeof(chart::Tile) + 6 * sizeof(chart::SolidVertex) + 603 * sizeof(std::uint16_t) +
            2 * sizeof(chart::FeatureRange);
        expect(resources.snapshot().cpuBytes == expectedBytes &&
               resources.snapshot().cpuBytes <= budget && resources.snapshot().temporaryBytes == 0,
               "A page must account for its resident feature ranges and release decompression memory");
        expect(chart::coverageContains(first, {1, 1}) && !chart::coverageContains(first, {301, 1}) &&
               !chart::coverageContains(first, {9, 9}), "Coverage must remain exact within the resident page");

        chart::ChartActivation activation;
        activation.addResident(first);
        chart::DesiredCharts view;
        view.generation = 1;
        view.charts = {first.id()};
        view.meshViewport = west;
        expect(activation.setDesired(view) &&
               activation.update() && activation.plan().complete(), "A loaded page should activate for its view");
        view.generation = 2;
        view.meshViewport = east;
        expect(activation.setDesired(view) &&
               activation.update() && !activation.plan().complete() && activation.plan().charts.empty() &&
               activation.plan().pending == std::vector<std::string>{first.id()},
               "A pan outside a page must schedule reload and avoid painting incomplete geometry");
        activation.markResourceLimited(first.id(), 2);
        activation.update();
        expect(activation.plan().settled() && !activation.plan().complete() &&
               activation.plan().resourceLimited == std::vector<std::string>{first.id()},
               "A page that cannot be admitted must report resource-limited coverage");

        const auto second = chart::readCache(path, nullptr, {}, {.region = east, .residentLimit = budget});
        expect(second.tiles.front().featureRanges.size() == 1 && second.tiles.front().featureRanges.front().record == 5 &&
               second.tiles.back().featureRanges.size() == 1 && second.tiles.back().featureRanges.front().record == 6,
               "Skipping earlier attributed tiles must preserve cached source ordinals");
        activation.removeResident(first);
        activation.addResident(second);
        expect(activation.update() && activation.plan().complete() && chart::coverageContains(second, {301, 1}),
               "A replacement page must retain coverage and clear previous resource limits");
        const auto noCoverage = chart::readCache(path, nullptr, {}, {.region = gap, .residentLimit = budget});
        expect(noCoverage.tiles.size() == 1 && !chart::coverageContains(noCoverage, {101, 1}),
               "Skipping all exact coverage tiles must not imply coverage across the cell bounds");
        auto wrap = west;
        wrap.west += chart::worldWidth;
        wrap.east += chart::worldWidth;
        const auto wrapped = chart::readCache(path, nullptr, {}, {.region = wrap, .residentLimit = budget});
        expect(wrapped.tiles.size() == first.tiles.size() &&
               chart::chartMeshCovers(wrapped.bounds, wrapped.meshPage, west) &&
               chart::coverageContains(wrapped, {chart::worldWidth + 1, 1}),
               "The same page must work across the antimeridian wrap");
    }
    expect(resources.snapshot().cpuBytes == 0, "Retiring the page must release its managed reservation");

    const chart::Bounds outside{400, 0, 410, 10};
    chart::ChartCacheReadStatistics emptyRead{};
    const auto empty = chart::readCache(path, nullptr, {}, {.region = outside, .statistics = &emptyRead});
    expect(empty.tiles.empty() && empty.meshPage && emptyRead.tileFramesRead == 0 &&
           emptyRead.compressedBytesRead == 0, "An empty viewport must skip all compressed frames");

    std::stop_source cancel;
    cancel.request_stop();
    chart::ChartCacheReadStatistics cancelledRead{};
    bool cancelled = false;
    try {
        static_cast<void>(chart::readCache(path, &resources, cancel.get_token(),
            {.region = west, .statistics = &cancelledRead}));
    } catch (const std::runtime_error& error) {
        cancelled = std::string_view(error.what()).find("cancel") != std::string_view::npos;
    }
    expect(cancelled && cancelledRead.tileFramesRead == 0 && resources.snapshot().cpuBytes == 0,
           "Cancellation must leave the cache and its managed reservations intact");

    const auto rejects = [&](chart::ChartCacheRead options) {
        try {
            static_cast<void>(chart::readCache(path, &resources, {}, options));
            return false;
        } catch (const chart::ResourcePressure&) {
            throw;
        } catch (const std::runtime_error&) {
            return resources.snapshot().cpuBytes == 0;
        }
    };
    constexpr std::size_t directoryEntryBytes = 112, orderOffset = 52;
    const auto directoryBytes = static_cast<std::streamoff>(
        source.name.size() + source.tiles.size() * directoryEntryBytes + sizeof(std::uint64_t));
    const auto lastFrameByte = -directoryBytes - 1;
    flipCacheByte(path, lastFrameByte, std::ios::end);
    expect(chart::readCache(path, &resources, {}, {.region = west}).tiles.size() == 2,
           "An offscreen frame checksum must not affect the west viewport");
    expect(rejects({.region = east}) && rejects({}), "East and full reads must reject the corrupt selected frame");
    expect(rejects({.metadataOnly = true, .verifyFrames = true}) &&
           rejects({.region = west, .verifyFrames = true}),
           "Cache reuse for preparation or first publication must reject a corrupt offscreen frame");
    flipCacheByte(path, lastFrameByte, std::ios::end);
    {
        chart::ChartCacheReadStatistics verified{};
        const auto metadata = chart::readCache(path, &resources, {},
            {.residentLimit = 1024, .statistics = &verified, .metadataOnly = true, .verifyFrames = true});
        expect(metadata.tiles.empty() && metadata.geometryCounts && verified.tileFramesRead == source.tiles.size(),
               "Validation should verify all frames without decoding a resident chart");
    }

    // Corrupt the otherwise valid draw order of the last, offscreen entry.
    const auto lastOrderOffset = static_cast<std::streamoff>(
        source.name.size() + (source.tiles.size() - 1) * directoryEntryBytes + orderOffset);
    flipCacheByte(path, -directoryBytes + lastOrderOffset, std::ios::end);
    expect(rejects({.region = west}) && rejects({.region = east}) && rejects({}),
           "Every read must validate the complete tile directory");

    chart::writeCache(path, source);
    {
        std::fstream file(path, std::ios::binary | std::ios::in | std::ios::out);
        constexpr std::string_view obsoleteMagic = "ENCMESH6";
        file.write(obsoleteMagic.data(), obsoleteMagic.size());
        file.close();
        expect(static_cast<bool>(file), "Could not replace the mesh cache signature");
    }
    bool unsupported = false;
    try {
        static_cast<void>(chart::readCache(path, &resources, {}, {.region = west}));
    } catch (const std::runtime_error& error) {
        unsupported = std::string_view(error.what()).find("Unsupported") != std::string_view::npos;
    }
    expect(unsupported && resources.snapshot().cpuBytes == 0,
           "An obsolete mesh cache signature must be rejected before decoding");
}

void testMeshBlocks(const fs::path& path) {
    const chart::Bounds bounds{0, 0, 10, 10};
    for (const unsigned count : {513U, 65538U}) {
        chart::Tile tile{.origin = {0, 0}, .bounds = bounds, .order = 1, .vertices = {}};
        for (unsigned i = 0; i < count; ++i) {
            tile.vertices.push_back({.x = static_cast<float>(i) / 8192, .y = i % 3 ? -0.0F : 1.0F,
                                     .offsetX = i % 2 ? -1.25F : 0.0F, .rgba = i * 2654435761U});
        }
        // Duplicate a triangle in reverse to force backward index deltas.
        for (unsigned i : {2U, 1U, 0U}) tile.vertices.push_back(tile.vertices[i]);
        chart::writeCache(path, {.name = "BLOCKS", .bounds = bounds, .tiles = {tile}});
        const auto loaded = chart::readCache(path);
        const auto& vertices = loaded.tiles.at(0).vertices;
        expect(vertices.size() == tile.vertices.size(), "Mesh index count changed");
        using Bits = std::array<std::uint32_t, 8>;
        for (std::size_t i = 0; i < vertices.size(); ++i) {
            expect(std::bit_cast<Bits>(vertices[i]) == std::bit_cast<Bits>(tile.vertices[i]),
                   "Mesh block changed vertex bits or triangle order");
        }
    }
}

// Line and pen quads use the compact segment encoding. Every corner, the
// drawing order and the pick ranges must still decode to identical bits.
void testMeshQuads(const fs::path& path) {
    using Bits = std::array<std::uint32_t, 8>;
    const chart::Bounds bounds{0, 0, 4096, 4096};
    const auto line = [](chart::Tile& tile, float ax, float ay, float bx, float by, std::uint32_t rgba,
                         float scale = 0, bool stroke = false, float width = 0.5F) {
        const auto length = std::hypot(bx - ax, by - ay);
        const auto nx = stroke ? (ay - by) / length * width : (ay - by) / (2 * length);
        const auto ny = stroke ? (bx - ax) / length * width : (bx - ax) / (2 * length);
        const chart::Vertex a{ax, ay, nx, ny, rgba, -1, 0, scale}, am{ax, ay, -nx, -ny, rgba, -1, 0, scale};
        const chart::Vertex b{bx, by, nx, ny, rgba, -1, 0, scale}, bm{bx, by, -nx, -ny, rgba, -1, 0, scale};
        const auto first = static_cast<std::uint32_t>(tile.vertices.size());
        for (const auto& corner : stroke ? std::array{a, am, b, am, b, bm} : std::array{a, am, b, b, am, bm}) {
            tile.vertices.push_back(corner);
        }
        tile.markFeature(first / 6 % 5 + 1, first);
    };
    for (const unsigned segments : {7U, 18000U}) {
        chart::Tile tile{.origin = {0, 0}, .bounds = bounds, .order = 3, .vertices = {},
                         .layer = chart::ChartLayer::contours};
        std::mt19937 random(segments);
        std::uniform_real_distribution<float> step(-3, 3);
        float x = 100, y = 200;
        for (unsigned i = 0; i < segments; ++i) {
            const auto nx = x + step(random), ny = y + step(random);
            switch (i % 9) {
            case 3: line(tile, x, y, nx, ny, 0x11223344U, -0.4F, true, 0.75F); break;
            case 4: line(tile, x, y, nx, ny, 0x11223344U, -0.4F, true, -0.75F); break;
            case 5: {
                // A plain triangle and half of a quad split across tiles.
                for (const chart::Vertex v : {chart::Vertex{x, y, 0, 0, 7}, chart::Vertex{nx, y, 0, 0, 7},
                                              chart::Vertex{x, ny, 0, 0, 8}}) tile.vertices.push_back(v);
                tile.vertices.push_back({x, y, 0.25F, -0.0F, 9, -1, 0, 0});
                tile.vertices.push_back({x, y, -0.25F, 0.0F, 9, -1, 0, 0});
                tile.vertices.push_back({nx, ny, 0.25F, -0.0F, 9, -1, 0, 0});
                break;
            }
            case 6: line(tile, x, y, nx, ny, 0xffU); line(tile, x, y, nx, ny, 0xffU); break;
            case 7: line(tile, -nx, -0.0F, ny, 3e-38F, 0xff00U, 0.5F); break;
            default: line(tile, x, y, nx, ny, i % 2 ? 0x55667788U : 0x99aabbccU);
            }
            x = nx;
            y = ny;
        }
        // Equal positions give a zero direction, so the offset is stored verbatim.
        tile.vertices.push_back({5, 5, 0.5F, 0, 1, -1, 0, 0});
        tile.vertices.push_back({5, 5, -0.5F, -0.0F, 1, -1, 0, 0});
        tile.vertices.push_back({5, 5, 0.5F, 0, 1, -1, 0, 0});
        tile.vertices.push_back({5, 5, 0.5F, 0, 1, -1, 0, 0});
        tile.vertices.push_back({5, 5, -0.5F, -0.0F, 1, -1, 0, 0});
        tile.vertices.push_back({5, 5, -0.5F, -0.0F, 1, -1, 0, 0});
        chart::writeCache(path, {.name = "QUADS", .bounds = bounds, .tiles = {tile}});
        const auto loaded = chart::readCache(path);
        const auto& decoded = loaded.tiles.at(0);
        expect(decoded.vertices.size() == tile.vertices.size(), "Quad mesh changed the corner count");
        for (std::size_t i = 0; i < tile.vertices.size(); ++i) {
            expect(std::bit_cast<Bits>(decoded.vertices[i]) == std::bit_cast<Bits>(tile.vertices[i]),
                   "Quad mesh changed vertex bits or triangle order");
        }
        expect(decoded.featureRanges.size() == tile.featureRanges.size() &&
               std::memcmp(decoded.featureRanges.data(), tile.featureRanges.data(),
                           tile.featureRanges.size() * sizeof(chart::FeatureRange)) == 0,
               "Quad mesh changed pick ranges");
    }
}

void testStreamedMeshVerification(const fs::path& path) {
    const chart::Bounds bounds{0, 0, 10, 10};
    chart::Tile tile{.origin = {0, 0}, .bounds = bounds, .order = 1, .vertices = {}};
    std::mt19937 random(17);
    std::uniform_real_distribution<float> coordinate(0, 10);
    constexpr std::size_t triangleCount = 8192;
    for (std::size_t i = 0; i < triangleCount * 3; ++i) {
        tile.vertices.push_back({.x = coordinate(random), .y = coordinate(random),
                                 .rgba = static_cast<std::uint32_t>(random())});
    }
    chart::writeCache(path, {.name = "ENC-VERIFY", .bounds = bounds, .tiles = {std::move(tile)}});
    chart::ChartCacheReadStatistics statistics;
    const chart::ChartCacheRead options{.statistics = &statistics, .metadataOnly = true, .verifyFrames = true};
    const auto metadata = chart::readCache(path, nullptr, {}, options);
    constexpr std::streamoff corruptionOffset = 128 * 1024;
    expect(metadata.tiles.empty() && statistics.tileFramesRead == 1 &&
           statistics.compressedBytesRead > static_cast<std::size_t>(corruptionOffset),
           "Verify a single compressed frame that spans multiple buffer reads");
    flipCacheByte(path, corruptionOffset);
    bool rejected = false;
    try {
        static_cast<void>(chart::readCache(path, nullptr, {}, options));
    } catch (const std::runtime_error& error) {
        rejected = std::string_view(error.what()).find("frame checksum mismatch") != std::string_view::npos;
    }
    expect(rejected, "Detect corruption in a compressed frame after refilling the verification buffer");
}

void testStreamedMeshPublication(const fs::path& path) {
    const chart::Chart metadata{.name = "ENC-STREAM", .bounds = {0, 0, 10, 10}, .tiles = {}};
    const chart::Tile tile{.origin = {0, 0}, .bounds = metadata.bounds, .order = 1,
                           .vertices = {{1, 1}, {1, 1, 1}, {1, 1, 0, 1},
                                        {2, 2}, {2, 2, 1}, {2, 2, 0, 1}},
                           .layer = chart::ChartLayer::soundings,
                           .featureRanges = {{7, 0, 3, 4.5F}, {7, 3, 3, 9.75F}}};
    chart::ResourceManager resources({.diskBytes = 1024 * 1024});
    {
        chart::TileSpool spool(path.parent_path());
        spool.append(tile, 0, 0);
        chart::ChartCacheWriter writer(path, {}, &resources);
        spool.replay([&](const chart::Tile& part) { writer.append(part); }, {});
        expect(!fs::exists(path) && resources.snapshot().diskBytes > 0,
               "Partially written tiles must remain private and reserve staging disk space");
        writer.finish(metadata);
        expect(chart::readCache(path).tiles.size() == 1,
               "The published file must be readable immediately after finishing");
    }
    const auto restored = chart::readCache(path);
    expect(resources.snapshot().diskBytes == 0 && restored.tiles.size() == 1,
           "Publishing a streamed mesh must release its staging reservation");
    const auto& ranges = restored.tiles.front().featureRanges;
    expect(ranges.size() == 2 && ranges[0].record == 7 && ranges[1].record == 7 &&
           ranges[0].firstVertex == 0 && ranges[1].firstVertex == 3 &&
           ranges[0].soundingDepth == 4.5F && ranges[1].soundingDepth == 9.75F,
           "Streamed mesh must preserve distinct sounding picks from the same record");

    const auto meshBytes = fs::file_size(path);
    chart::ResourceManager constrained({.diskBytes = meshBytes + 128});
    {
        chart::ChartCacheWriter writer(path, {}, &constrained);
        writer.append(tile);
        writer.finish(metadata);
    }
    expect(constrained.snapshot().peakDiskBytes < 2 * meshBytes &&
           constrained.snapshot().diskBytes == 0 && chart::readCache(path).tiles.size() == 1,
           "Mesh publication needs staging space for only one complete copy plus the directory entries");

    std::stop_source stop;
    bool canceled = false;
    try {
        chart::ChartCacheWriter writer(path, stop.get_token(), &resources);
        writer.append(tile);
        writer.append(tile);
        stop.request_stop();
        writer.finish(metadata);
    } catch (const std::runtime_error& error) {
        canceled = std::string_view(error.what()).find("cancel") != std::string_view::npos;
    }
    expect(canceled && resources.snapshot().diskBytes == 0 && chart::readCache(path).tiles.size() == 1,
           "Canceling mesh publication must preserve the previous cache");
    // Cross the 64 KiB inline directory limit and check both sides of the spill.
    chart::ChartCacheWriter many(path, {});
    for (unsigned i = 0; i < 600; ++i) many.append(tile);
    many.finish(metadata);
    const auto spilled = chart::readCache(path);
    expect(spilled.tiles.size() == 600 && spilled.tiles.front().featureRanges[0].record == 7 &&
           spilled.tiles.back().featureRanges[1].soundingDepth == 9.75F,
           "Directory spill must preserve early and late frame metadata");
}

void testTileSpoolCoalescing(const fs::path& directory) {
    constexpr std::size_t tiles = 129;
    constexpr std::size_t fragments = 4;
    constexpr std::size_t frameLimit = 6144;
    chart::Tile part{.origin = {}, .bounds = {0, 0, 1, 1}, .order = 1,
                     .vertices = std::vector<chart::Vertex>(3, {.u = 0}),
                     .reliefRanges = {{chart::ReliefKind::buoy, 0, 3}},
                     .layer = chart::ChartLayer::symbols,
                     .layoutRanges = {{1, 0, 3, 0, chart::LayoutKind::symbol, false}},
                     .featureRanges = {{3, 0, 3, 7.25F}}};
    for (const bool basicOrder : {false, true}) {
        chart::TileSpool spool(directory, basicOrder);
        for (std::size_t source = 0; source < fragments; ++source) {
            for (std::size_t x = 0; x < tiles; ++x) {
                part.origin = {static_cast<double>(x), 0};
                part.bounds = {part.origin.x, 0, part.origin.x + 1, static_cast<double>(source + 1)};
                part.vertices.expanded().front().rgba = static_cast<std::uint32_t>(source);
                spool.append(part, x, 0);
            }
        }
        part.origin = {5, 6};
        part.bounds = {5, 6, 6, 7};
        spool.append(part, 0, 0);
        std::size_t frames = 0;
        spool.replay([&](const chart::Tile& tile) {
            if (frames++ == 1) {
                expect(tile.vertices.size() == 3 && tile.origin == chart::Point{5, 6} && tile.bounds == part.bounds,
                       "A different local origin must retain its own frame and bounds");
                return;
            }
            const auto x = static_cast<double>(frames == 1 ? 0 : frames - 2);
            expect(tile.vertices.size() == fragments * 3 && tile.origin == chart::Point{x, 0} &&
                       tile.bounds == chart::Bounds{x, 0, x + 1, fragments},
                   "Interleaved fragments must coalesce in spatial order and retain their combined bounds");
            expect(tile.reliefRanges.size() == fragments && tile.layoutRanges.size() == fragments &&
                       tile.featureRanges.size() == fragments,
                   "Coalesced frames must retain the original portrayal and pick ranges");
            for (std::size_t source = 0; source < fragments; ++source) {
                const auto first = source * 3;
                expect(tile.vertices[first].rgba == source && tile.reliefRanges[source].firstVertex == first &&
                           tile.layoutRanges[source].firstVertex == first &&
                           tile.featureRanges[source].firstVertex == first &&
                           tile.featureRanges[source].soundingDepth == 7.25F,
                       "Coalescing must retain vertex paint order and rebase each range to the frame");
            }
        }, {});
        expect(frames == tiles + 1, "Each interleaved tile origin must produce just one frame");
    }

    chart::TileSpool dense(directory);
    dense.append(part, 0, 0);
    part.vertices.resize(frameLimit + 6, {.u = 0});
    part.reliefRanges.front().vertexCount = static_cast<std::uint32_t>(part.vertices.size());
    part.layoutRanges.clear();
    const chart::VisibilityController rayController{{-75'000, 12'000},
        {.feature = 42, .sourceScale = 50'000, .fallbackMpp = 50, .category = chart::VisibilityClass::offshoreAid,
         .source = chart::ScaleSource::s57}};
    part.markLayout({0, 0, part.reliefRanges.front().vertexCount, 0, chart::LayoutKind::geometry, false,
                     {.feature = 11, .parent = 42, .dependentGeometry = true}}, &rayController);
    part.featureRanges.front().vertexCount = part.reliefRanges.front().vertexCount;
    dense.append(part, 0, 0);
    std::size_t frames = 0;
    dense.replay([&](const chart::Tile& tile) {
        const bool first = frames++ == 0;
        const auto count = first ? frameLimit : 9;
        const std::size_t offset = first ? 3 : 0;
        expect(tile.vertices.size() == count && tile.bounds == part.bounds &&
                   tile.reliefRanges.back().firstVertex == offset && tile.reliefRanges.back().vertexCount == count - offset &&
                   tile.layoutRanges.back().firstVertex == offset && tile.layoutRanges.back().vertexCount == count - offset &&
                   tile.featureRanges.back().firstVertex == offset && tile.featureRanges.back().vertexCount == count - offset,
               "A large fragment must split on a triangle boundary and preserve all intersecting range pieces");
        const auto* controller = tile.geometryController(tile.layoutRanges.back());
        expect(controller && *controller == rayController && tile.visibilityControllers.size() == 1,
               "Every staged ray fragment must keep its own controlling light");
    }, {});
    expect(frames == 2, "A dense tile must occupy just the number of bounded frames its vertices require");

    // Replay compressed chunks from both sides of the RAM limit, interleaved
    // with raw chunks. Sorting must use the stored offsets, not decoded sizes.
    chart::TileSpool packed(directory);
    chart::Tile sample{.origin = {}, .bounds = {0, 0, 1, 1}};
    for (unsigned order = 12; order > 0; --order) {
        sample.order = order;
        const auto count = order % 2 ? frameLimit : 3;
        sample.vertices.resize(count);
        for (std::size_t j = 0; j < count; ++j) {
            sample.vertices.expanded()[j] = {.x = static_cast<float>(j), .y = static_cast<float>(order),
                                             .rgba = order, .u = -1};
        }
        sample.featureRanges = {{order, 0, static_cast<std::uint32_t>(count), 7.25F}};
        packed.append(sample, 0, 0);
    }
    for (int pass = 0; pass < 2; ++pass) {
        unsigned next = 1;
        packed.replay([&](const chart::Tile& tile) {
            expect(tile.order == next && tile.vertices.size() == (next % 2 ? frameLimit : 3) &&
                       tile.featureRanges.size() == 1 && tile.featureRanges.front().vertexCount == tile.vertices.size(),
                   "Packed and raw spills must preserve paint order and attribution");
            for (std::size_t j = 0; j < tile.vertices.size(); ++j) {
                const auto v = tile.vertices[j];
                expect(v.x == static_cast<float>(j) && v.y == static_cast<float>(next) && v.rgba == next,
                       "Spilling a compressed tile changed a vertex");
            }
            ++next;
        }, {});
        expect(next == 13, "A replay lost a staged tile");
    }
}

void testStagedCatalogueAttribution(const fs::path& directory) {
    chart::CatalogueMarkSpool spool(directory, {});
    spool.append(chart::EncPoint{.x = 1, .y = 1, .acronym = "BOYSPP",
                                .attributes = {{"LNAM_REFS", "mark"}}, .source_record = 17});
    spool.append(chart::EncPoint{.x = 2, .y = 2, .acronym = "TOPMAR",
                                .attributes = {{"LNAM", "mark"}, {"TOPSHP", "3"}, {"SCAMIN", "19999999.0"}},
                                .source_record = 41});
    spool.append(chart::EncPoint{.x = 3, .y = 3, .acronym = "BOYSPP", .attributes = {}, .source_record = 51});
    spool.append(chart::EncPoint{.x = 3, .y = 3, .acronym = "BCNSPP", .attributes = {}, .source_record = 52});
    spool.append(chart::EncPoint{.x = 3, .y = 3, .acronym = "TOPMAR",
                                .attributes = {{"TOPSHP", "4"}}, .source_record = 53});
    spool.append(chart::EncPoint{.x = 4, .y = 4, .acronym = "BOYSPP", .attributes = {}, .source_record = 61});
    spool.append(chart::EncPoint{.x = 4, .y = 4, .acronym = "TOPMAR",
                                .attributes = {{"TOPSHP", "5"}}, .source_record = 62});
    std::size_t replayed = 0;
    spool.forEachBatch(10'000, [&](const chart::EncScene& batch) {
        for (const auto& point : batch.points) {
            const auto record = point.source_record;
            if (record == 17) {
                expect(point.resolvedTopmark == 3 && point.resolvedTopmarkRecord == 41 &&
                       point.resolvedTopmarkScale == 19'999'999,
                       "Streamed buoy symbol must preserve its linked topmark's identity and source-scale limit");
            } else if (record == 41 || record == 62) {
                expect(point.attachedTopmark, "Streamed topmark must retain its attachment");
            } else if (record == 61) {
                expect(point.resolvedTopmark == 5 && point.resolvedTopmarkRecord == 62,
                       "An unambiguous co-located topmark must retain its attachment");
            } else {
                expect(record >= 51 && record <= 53 && !point.resolvedTopmark && !point.attachedTopmark,
                       "Unrelated co-located features must retain independent identities");
            }
            ++replayed;
        }
    }, {});
    expect(replayed == 7, "Streamed mark staging must replay both linked and unrelated records");
}

void benchmarkMeshPaging(std::string_view mode, const fs::path& path) {
    if (mode == "write") {
        if (fs::exists(path)) throw std::runtime_error("Benchmark mesh already exists");
        chart::Chart source{.name = "SYNTHETIC", .bounds = {0, 0, 799, 799}, .tiles = {}};
        std::uint32_t state = 1234567;
        const auto coordinate = [&] {
            state = state * 1664525U + 1013904223U;
            return static_cast<float>((state >> 8U) % 9'000) * 0.01F;
        };
        for (unsigned row = 0; row < 8; ++row) {
            for (unsigned column = 0; column < 8; ++column) {
                const chart::Point origin{column * 100.0, row * 100.0};
                auto& tile = source.tiles.emplace_back();
                tile.origin = origin;
                tile.bounds = {origin.x, origin.y, origin.x + 90, origin.y + 90};
                tile.order = 1;
                tile.vertices.reserve(60'000);
                for (unsigned vertex = 0; vertex < 60'000; ++vertex) {
                    tile.vertices.push_back({coordinate(), coordinate()});
                }
            }
        }
        chart::writeCache(path, source);
        std::cout << "cache_bytes=" << fs::file_size(path) << '\n';
        return;
    }
    if (mode != "full" && mode != "viewport") throw std::runtime_error("Invalid mesh benchmark mode");
    chart::ResourceManager resources({256U << 20U, 32U << 20U, 0, 0});
    chart::ChartCacheReadStatistics io{};
    chart::ChartCacheRead options{.statistics = &io};
    if (mode == "viewport") options.region = chart::Bounds{-1, -1, 193, 193};
    const auto start = std::chrono::steady_clock::now();
    const auto resident = chart::readCache(path, &resources, {}, options);
    const std::chrono::duration<double, std::milli> elapsed = std::chrono::steady_clock::now() - start;
    expect(resident.tiles.size() == (mode == "viewport" ? 4U : 64U), "Unexpected benchmark mesh tile count");
    const auto managed = resources.snapshot();
    struct rusage statistics {};
    if (getrusage(RUSAGE_SELF, &statistics) != 0) throw std::runtime_error("Cannot measure peak RSS");
    std::cout << "mode=" << mode << " tiles=" << resident.tiles.size() << " resident_bytes=" << managed.cpuBytes
              << " peak_managed_bytes=" << managed.peakCpuBytes << " peak_rss_kib=" << statistics.ru_maxrss
              << " compressed_bytes_read=" << io.compressedBytesRead << " tile_frames_read=" << io.tileFramesRead
              << " decode_ms=" << elapsed.count() << '\n';
}

void testNonregularCache(const fs::path& path) {
    expect(::mkfifo(path.c_str(), 0600) == 0, "Could not create the nonregular cache fixture");
    const auto rejects = [](auto&& read) {
        try {
            read();
            return false;
        } catch (const std::runtime_error&) {
            return true;
        }
    };
    expect(rejects([&] { static_cast<void>(chart::readCache(path)); }), "Chart mesh cache reader accepted a pipe");
    expect(rejects([&] { static_cast<void>(chart::readWholeFile(path, 32)); }), "Cache file reader accepted a pipe");
}

void testCache(const fs::path& path) {
    const std::array<chart::Vertex, 6> vertices{{
        {0, 0, 0, 0, chart::color(70, 20, 200)},
        {4, 0, 2, 0, chart::color(70, 20, 201)},
        {0, 4, 0, 2, chart::color(70, 20, 202)},
        {0, 0, 0, 0, chart::color(255, 255, 255), 0.25F, 0.5F, -3.0F},
        {0, 0, 2, 0, chart::color(255, 255, 255), 0.75F, 0.5F, -3.0F},
        {0, 0, 0, 2, chart::color(255, 255, 255), 0.25F, 1.0F, -3.0F}
    }};
    const chart::Bounds bounds{100.0, 200.0, 104.0, 204.0};
    const chart::VisibilityMetadata soundingVisibility{.feature = 0xf123456789abcdefULL, .sourceScale = 19'999'999,
        .ruleScale = 21500, .fallbackMpp = 7.5F, .compilationMpp = 12, .category = chart::VisibilityClass::sounding,
        .source = chart::ScaleSource::s57, .isolatedSounding = true};
    const chart::VisibilityMetadata sectorVisibility{.feature = 201, .parent = 202, .sourceScale = 110000,
        .ruleScale = 120000, .fallbackMpp = 125, .compilationMpp = 130, .category = chart::VisibilityClass::offshoreAid,
        .source = chart::ScaleSource::s101, .mandatory = true, .dependentGeometry = true, .ruleOverridesSource = true};
    const chart::VisibilityController rayController{{-325'000.25, 800'000.5},
        {.feature = 202, .parent = 303, .sourceScale = 19'999'999, .ruleScale = 95'000, .fallbackMpp = 125,
         .compilationMpp = 130, .category = chart::VisibilityClass::offshoreAid, .source = chart::ScaleSource::s101},
        {.feature = 303, .sourceScale = 90'000, .ruleScale = 75'000, .category = chart::VisibilityClass::channelAid,
         .source = chart::ScaleSource::s101}};
    const chart::Tile alternateSoundings{.origin = {100.0, 200.0}, .bounds = bounds, .order = 8,
        .vertices = {vertices.begin() + 3, vertices.end()}, .layer = chart::ChartLayer::soundings,
        .soundingUnit = chart::SoundingUnit::fathoms,
        .layoutRanges = {{1, 0, 3, 4.5F, chart::LayoutKind::sounding, false, soundingVisibility}},
        .featureRanges = {{26, 0, 3, 4.5F}}};
    chart::Chart source{
        "US5CACHE", bounds, 25000, 5,
        {{{100.0, 200.0}, bounds, 7, 12.0F, {vertices.begin(), vertices.end()},
            {{chart::ReliefKind::area, 0, 3}, {chart::ReliefKind::buoy, 3, 3}}, chart::ChartLayer::areas,
            chart::SoundingUnit::any, {}},
            alternateSoundings},
        std::make_shared<const chart::SymbolAtlas>(chart::SymbolAtlas{{0, 0, 0, 255}, 1, 1}), {}, {2, 3}
    };
    auto& sector = source.tiles.front();
    sector.markLayout({0, 0, 3, 0, chart::LayoutKind::geometry, false, sectorVisibility}, &rayController);
    sector.markLayout({2, 3, 3, 0, chart::LayoutKind::symbol, false,
                       {.feature = 202, .fallbackMpp = 125, .category = chart::VisibilityClass::offshoreAid}});
    auto allOptional = sector;
    allOptional.layoutRanges.front().visibility.mandatory = false;
    expect(chart::standardTileScaleUpperBound(allOptional) > 0,
           "Mandatory envelope test must otherwise admit a finite scale bound");
    chart::writeCache(path, source);
    const auto restored = chart::readCache(path);
    expect(restored.name == source.name && restored.compilationScale == source.compilationScale &&
        restored.usageBand == source.usageBand && restored.bounds.north == source.bounds.north,
        "Cached chart metadata changed");
    expect(restored.tiles.size() == 2 && restored.tiles.front().vertices.size() == vertices.size() &&
        restored.tiles.front().vertices[2].offsetY == vertices[2].offsetY &&
        restored.tiles.front().vertices[2].rgba == vertices[2].rgba, "Cached chart vertices changed");
    const auto& solid = restored.tiles.front().vertices.front();
    const auto& textured = restored.tiles.front().vertices.back();
    expect(solid.u == -1 && solid.v == 0 && solid.offsetScale == 0, "Solid vertex defaults changed");
    expect(textured.u == vertices.back().u && textured.v == vertices.back().v &&
        textured.offsetScale == vertices.back().offsetScale, "Cached atlas vertex changed");
    const auto& ranges = restored.tiles.front().reliefRanges;
    expect(ranges.size() == 2 && ranges.front().kind == chart::ReliefKind::area &&
        ranges.back().kind == chart::ReliefKind::buoy && ranges.back().firstVertex == 3 &&
        ranges.back().vertexCount == 3, "Cached steep relief feature ranges changed");
    auto lit = source;
    lit.tiles.front().reliefRanges.back().kind = chart::ReliefKind::lighthouse;
    chart::writeCache(path, lit);
    expect(chart::readCache(path).tiles.front().reliefRanges.back().kind == chart::ReliefKind::lighthouse,
           "Cached lighthouse relief range changed");
    chart::writeCache(path, source);
    expect(!restored.atlas, "The source loader must attach the shared atlas after reading each chart");
    std::size_t decodeBytes;
    {
        chart::ResourceManager resources({1024 * 1024, 600 * 1024, 0, 0});
        const auto managed = chart::readCache(path, &resources);
        const auto snapshot = resources.snapshot();
        expect(managed.managedMemory && snapshot.temporaryBytes == 0 && snapshot.cpuBytes > 0,
               "A streamed cache must retain only the resident chart charge");
        decodeBytes = snapshot.peakTemporaryBytes;
    }
    // Keep other work charged while a completed preparation passes its
    // capacity to the whole-chart decoder. An unshared charge cannot fit.
    for (const auto inherited : {decodeBytes, decodeBytes / 2}) {
        constexpr auto otherBytes = 64 * 1024;
        const auto limit = decodeBytes + otherBytes;
        chart::ResourceManager resources({.cpuBytes = 1024 * 1024, .temporaryBytes = limit});
        const auto other = resources.tryReserve(chart::ResourceKind::preparation, otherBytes);
        auto preparation = resources.tryReserve(chart::ResourceKind::preparation, inherited);
        expect(other && preparation, "Cannot reserve scratch for the cache handoff fixture");
        if (inherited == decodeBytes) {
            bool rejected = false;
            try {
                static_cast<void>(chart::readCache(path, &resources));
            } catch (const chart::ResourcePressure&) {
                rejected = true;
            }
            expect(rejected, "A cache read without a workspace handoff unexpectedly fit");
        }
        const auto managed = chart::readCache(path, &resources, {}, {.preparation = &*preparation});
        const auto snapshot = resources.snapshot();
        expect(managed.managedMemory && managed.tiles.size() == source.tiles.size() &&
               !preparation->bytes() && snapshot.temporaryBytes == otherBytes &&
               snapshot.peakTemporaryBytes == limit,
               "Cache handoff must reuse temporary memory and release the combined workspace");
    }
    {
        chart::ResourceManager resources({8 * 1024, 4 * 1024, 0, 0});
        bool rejected = false;
        try {
            static_cast<void>(chart::readCache(path, &resources));
        } catch (const chart::ResourcePressure&) {
            rejected = true;
        }
        expect(rejected && resources.snapshot().cpuBytes == 0, "Cache pressure must release partial work");
        expect(chart::readCache(path).name == source.name, "Cache pressure must leave the on-disk mesh usable");
    }
    expect(restored.tiles.back().layer == chart::ChartLayer::soundings &&
           restored.tiles.back().soundingUnit == chart::SoundingUnit::fathoms,
           "Cached sounding layer or unit changed");
    const auto& layout = restored.tiles.back().layoutRanges;
    expect(layout.size() == 1 && layout.front().group == 1 && layout.front().vertexCount == 3 &&
           layout.front().rank == 4.5F && layout.front().kind == chart::LayoutKind::sounding &&
           layout.front().visibility == soundingVisibility &&
           restored.rejected.date == 2 && restored.rejected.category == 3,
           "Cached layout or visibility diagnostics changed");
    const double largestSoundingScale = 12 * chart::maximumVisibilityDensity * chart::optionalVisibilityHysteresis;
    expect(restored.tiles.back().maxStandardMpp >= largestSoundingScale &&
           restored.tiles.back().maxStandardMpp - largestSoundingScale < 0.001 &&
           restored.tiles.front().maxStandardMpp == 0,
           "Optional tile bound rejected a supported density/hysteresis range or skipped mandatory geometry");
    const auto& sectors = restored.tiles.front().layoutRanges;
    expect(sectors.size() == 2 && sectors.front().kind == chart::LayoutKind::geometry &&
           sectors.front().visibility == sectorVisibility && sectors.front().vertexCount == 3,
           "Cached point geometry lost its safety classification or parent linkage");
    const auto* controller = restored.tiles.front().geometryController(sectors.front());
    expect(controller && *controller == rayController,
           "Cache changed the offscreen light position or its scale eligibility");
    const auto& pickRanges = restored.tiles.back().featureRanges;
    expect(pickRanges.size() == 1 && pickRanges.front().record == 26 &&
           pickRanges.front().vertexCount == 3 && pickRanges.front().soundingDepth == 4.5F,
           "Cached ENC pick records changed");

    auto invalid = source;
    auto& vertex = invalid.tiles.front().vertices.expanded().back();
    auto rejectsWrite = [&]() {
        try {
            chart::writeCache(path, invalid);
            return false;
        } catch (const std::runtime_error&) {
            return true;
        }
    };
    vertex.v = 1.5F;
    expect(rejectsWrite(), "Accepted out-of-range atlas coordinates");
    vertex = vertices.back();
    vertex.offsetScale = std::numeric_limits<float>::infinity();
    expect(rejectsWrite(), "Accepted a non-finite reference scale");
    vertex = vertices.front();
    expect(rejectsWrite(), "Accepted mixed solid and atlas vertices in the same triangle");
    vertex = vertices.back();
    auto& range = invalid.tiles.front().reliefRanges.back();
    range.firstVertex = 0;
    expect(rejectsWrite(), "Accepted overlapping relief features");
    range.firstVertex = 3;
    range.vertexCount = 6;
    expect(rejectsWrite(), "Accepted a relief range beyond the tile vertices");
    range.vertexCount = 3;
    range.kind = static_cast<chart::ReliefKind>(255);
    expect(rejectsWrite(), "Accepted an unknown relief feature kind");
    range.kind = chart::ReliefKind::geographicLabel;
    vertex.x += 1;
    expect(rejectsWrite(), "Accepted a relief label with inconsistent anchors");
    invalid = source;
    invalid.tiles.back().layer = chart::ChartLayer::contours;
    expect(rejectsWrite(), "Accepted alternate sounding units on a contour tile");
    invalid = source;
    invalid.tiles.back().featureRanges.push_back({26, 0, 3, 9.0F});
    expect(rejectsWrite(), "Accepted overlapping ENC pick ranges");
    invalid = source;
    invalid.tiles.back().layoutRanges.front().visibility.fallbackMpp = std::numeric_limits<float>::quiet_NaN();
    expect(rejectsWrite(), "Accepted a non-finite semantic visibility limit");
    invalid = source;
    invalid.tiles.back().layoutRanges.front().visibility.source = static_cast<chart::ScaleSource>(255);
    expect(rejectsWrite(), "Accepted an unknown source-scale provenance");
    invalid = source;
    invalid.tiles.front().layoutRanges.front().visibility.dependentGeometry = false;
    expect(rejectsWrite(), "Accepted point geometry without its dependency flag");
    invalid = source;
    invalid.tiles.front().layoutRanges.front().group = 2;
    expect(rejectsWrite(), "Accepted an out-of-range geometry controller index");
    invalid = source;
    invalid.tiles.front().visibilityControllers.front().anchor.y = std::numeric_limits<double>::quiet_NaN();
    expect(rejectsWrite(), "Accepted a geometry controller at a non-finite location");
    invalid = source;
    invalid.tiles.front().visibilityControllers.front().visibility.feature = 303;
    expect(rejectsWrite(), "Accepted a geometry controller belonging to a different feature");
    invalid = source;
    invalid.tiles.front().visibilityControllers.front().support.feature = 404;
    expect(rejectsWrite(), "Accepted a geometry controller support belonging to a different feature");
    expect(chart::readCache(path).tiles.front().vertices.back().u == vertices.back().u,
        "Failed cache writes replaced the previous mesh");

    auto rejects = [&]() {
        try {
            (void)chart::readCache(path);
            return false;
        } catch (const std::exception&) {
            return true;
        }
    };

    flipCacheByte(path, -8, std::ios::end);
    expect(rejects(), "Accepted corrupt mesh");

    chart::writeCache(path, source);
    fs::resize_file(path, fs::file_size(path) - 1);
    expect(rejects(), "Accepted truncated mesh");

    auto withAnnotation = source;
    auto& annotation = withAnnotation.tiles.back();
    annotation.layer = chart::ChartLayer::symbols;
    annotation.soundingUnit = chart::SoundingUnit::feet;
    annotation.layoutRanges.front().kind = chart::LayoutKind::text;
    annotation.featureRanges.front().soundingDepth = 0;
    chart::writeCache(path, withAnnotation);
    const auto reopened = chart::readCache(path);
    expect(reopened.tiles.back().layer == chart::ChartLayer::symbols &&
           reopened.tiles.back().soundingUnit == chart::SoundingUnit::feet,
           "Cache did not preserve the chart layer and display unit of a depth annotation");

    for (const auto& entry : fs::directory_iterator(path.parent_path())) {
        expect(entry.path() == path, "A cache write left a staged file behind");
    }
}

void testCompactPages(const fs::path& path) {
    using namespace chart;
    const Bounds bounds{0, 0, 10, 10};
    Chart source{"US5QUADS", bounds, 12000, 5, {}};
    const std::uint32_t color = paletteToken(3);
    const Vertex a{4, 5, -3, 2, color, .1F, .25F, -3.5F};
    const Vertex b{4, 5, 1, 5, color, .4F, .25F, -3.5F};
    const Vertex c{4, 5, 0, -2, color, .1F, .75F, -3.5F};
    const Vertex d{4, 5, 4, 1, color, .4F, .75F, -3.5F};
    Tile quad{{}, bounds, 1, 0, {a, b, c, c, b, d}};
    quad.featureRanges = {{1, 0, 6, 4.25F}};
    source.tiles.push_back(quad);
    quad.featureRanges = {{1, 0, 3, 4.25F}, {2, 3, 3, 4.25F}};
    source.tiles.push_back(quad);
    quad.featureRanges.clear();
    quad.vertices.expanded()[3].offsetY += .25F;
    source.tiles.push_back(quad);
    source.tiles.push_back({{}, bounds, 2, 0, {{0, 0, 0, 0, color}, {0, 1, 0, 0, color}, {1, 0, 0, 0, color}}});
    writeCache(path, source);
    const auto restored = readCache(path);
    expect(restored.tiles.size() == 4, "Compact test lost a page");
    const auto& glyphs = restored.tiles[0].vertices;
    expect(glyphs.format() == VertexFormat::glyph && glyphs.records() == 1 && glyphs.uploadBytes() == 64 &&
           restored.tiles[0].featureRanges.front().soundingDepth == 4.25F,
           "An intact rotated quad did not preserve its anchor, depth or representation");
    const auto& solid = restored.tiles[3].vertices;
    expect(solid.format() == VertexFormat::solid && !solid.wide() && solid.indexCount() == 3 &&
           solid.vertexBytes().size() == 36 && solid.uploadBytes() == 44, "Solid stream stride or padding changed");
    std::array<std::byte, 44> bytes;
    bytes.fill(std::byte{255});
    solid.upload(bytes.data());
    expect(bytes[42] == std::byte{} && bytes[43] == std::byte{}, "Index upload has uninitialized padding");
    for (std::size_t i = 0; i < source.tiles.size(); ++i) {
        const auto& page = restored.tiles[i].vertices;
        if (i == 1 || i == 2) {
            expect(page.format() == VertexFormat::general && page.indexCount() == 6 && !page.wide(),
                   "Split record or clipped triangles became an indivisible instance");
        }
        expect(std::ranges::equal(page.range(0, page.size()), source.tiles[i].vertices.expanded(),
            [](Vertex left, Vertex right) { return !std::memcmp(&left, &right, sizeof(Vertex)); }),
            "Compact geometry changed triangle order or precision");
    }
}

void testSharedVertices(const fs::path& path) {
    std::vector<chart::Vertex> vertices;
    for (int row = 0; row < 200; ++row) {
        for (int column = 0; column < 200; ++column) {
            const auto x = static_cast<float>(column), y = static_cast<float>(row);
            const auto rgba = chart::color(static_cast<unsigned>(row % 7), 40, 90);
            for (const auto& corner : {std::array{x, y}, {x + 1, y}, {x, y + 1},
                                       {x + 1, y}, {x + 1, y + 1}, {x, y + 1}}) {
                vertices.push_back({corner[0], corner[1], 0, 0, rgba});
            }
        }
    }
    // A pixel-sized mark and a world-sized symbol keep every attribute.
    vertices.push_back({5, 5, -0.0F, 1.5F, chart::color(11, 22, 33, 128)});
    vertices.push_back({5, 5, 2.0F, 0, chart::color(11, 22, 33, 128)});
    vertices.push_back({5, 5, 0, 2.0F, chart::color(11, 22, 33, 128)});
    vertices.push_back({7, 7, 0, 0, chart::color(255, 255, 255), 0.25F, 0.5F, 3.0F});
    vertices.push_back({7, 7, 2, 0, chart::color(255, 255, 255), 0.75F, 0.5F, 3.0F});
    vertices.push_back({7, 7, 0, 2, chart::color(255, 255, 255), 0.25F, 1.0F, 3.0F});
    const chart::Bounds bounds{0, 0, 201, 201};
    chart::Chart source{"US5SHARE", bounds, 12000, 5, {}};
    source.tiles.push_back({{1000, 2000}, bounds, 3, 0, vertices, {{chart::ReliefKind::area, 0, 240000}}});
    chart::writeCache(path, source);
    expect(fs::file_size(path) < vertices.size() * sizeof(chart::Vertex) / 20,
           "Shared vertices were not stored once");
    const auto restored = chart::readCache(path);
    expect(restored.tiles.size() == 1 && restored.tiles.front().vertices.size() == vertices.size() &&
           std::ranges::equal(restored.tiles.front().vertices.range(0, vertices.size()), vertices,
               [](auto a, auto b) { return std::memcmp(&a, &b, sizeof(a)) == 0; }),
           "Shared vertices did not restore exactly");
    expect(restored.tiles.front().vertices.wide() && restored.tiles.front().vertices.records() > 65536 &&
           restored.tiles.front().vertices.indexCount() == vertices.size(), "Wide cache indices were expanded or truncated");
    expect(restored.tiles.front().reliefRanges.size() == 1 &&
           restored.tiles.front().reliefRanges.front().vertexCount == 240000, "Relief ranges changed");
}

} // namespace

// A stylesheet with the 67 colors of an IHO palette, each a shade of the base.
std::string paletteStylesheet(unsigned base) {
    std::string css;
    std::vector<std::string> names{"CHBLK", "DEPCN", "DEPDW", "LANDA", "LANDF", "DEPIT", "DEPVS", "DEPMS", "DEPMD"};
    while (names.size() < 67) names.push_back("TOKEN" + std::to_string(names.size()));
    for (std::size_t index = 0; index < names.size(); ++index) {
        std::array<char, 32> hex{};
        std::snprintf(hex.data(), hex.size(), "%02x%02x%02x", base, static_cast<unsigned>(index), 255 - base);
        css += ".f" + names[index] + " {fill:#" + hex.data() + "}\n";
    }
    return css;
}

void testPaletteTokens() {
    static_assert(chart::oseaWaterTint(chart::color(0, 60, 255, 170), chart::color(90, 120, 60))
                  == chart::color(30, 80, 190, 170));
    const auto day = paletteStylesheet(20);
    const auto tokens = chart::PaletteColors::tokens(day);
    for (const auto base : {20U, 90U, 200U}) {
        const chart::PaletteColors display(day, paletteStylesheet(base));
        const auto colors = chart::paletteTokenColors(display);
        expect(colors.size() == chart::paletteTokenCount, "Every token index needs a palette entry");
        for (const auto* name : {"CHBLK", "LANDA", "TOKEN66"}) {
            const auto token = tokens.color(name);
            expect((token & 0xffffU) == (chart::paletteToken(0) & 0xffffU),
                   "Catalogue colors and the renderer must share the palette token encoding");
            expect(colors[(token >> 16U) & 0xffU] == display.color(name),
                   "A palette token resolved to another color of the palette");
        }
        for (unsigned i = 0; i < chart::oseaDepthNames.size(); ++i) {
            const auto name = chart::oseaDepthNames[i];
            const auto token = tokens.color(name);
            const auto fill = chart::oseaDepthFill(tokens, (token & 0xffffffU) | 0xaa000000U);
            expect(fill == chart::paletteToken(chart::oseaDepthFirst + i, 170), "Incorrect patterned depth token");
            expect(colors[chart::oseaDepthFirst + i] == display.color(name), "Changed depth color");
        }
        expect(chart::oseaDepthFill(tokens, tokens.color("LANDA")) == tokens.color("LANDA"),
               "Land received a survey pattern");
        expect(colors.back() == chart::paletteToken(chart::paletteTokenCount - 1),
               "Indices beyond the palette should keep their token value");
    }
}

void testNoaaRasterPadding() {
    // A 1280 by 800 pixel view at 10 m per pixel off Boston.
    const chart::Bounds visible{-7911400.0, 5209000.0, -7898600.0, 5217000.0};
    const auto padded = chart::padNoaaRaster(visible, 1280, 800);
    expect(chart::noaaRasterCovers(padded, visible, 1280, 800), "Padded NOAA image does not cover its view");
    expect(close((padded.bounds.east - padded.bounds.west) / padded.width, 10.0) &&
               close((padded.bounds.north - padded.bounds.south) / padded.height, 10.0),
           "Padded NOAA image changed the portrayal scale");
    expect(padded.width >= 1280 + 2 * 320 && padded.height >= 800 + 2 * 200 &&
               padded.width % 128 == 0 && padded.height % 128 == 0,
           "NOAA image padding is not a quarter view on each side on the pixel grid");
    expect(static_cast<std::uint64_t>(padded.width) * padded.height <= chart::maxNoaaRasterPixels,
           "Padded NOAA image exceeds the pixel limit");

    // A small pan stays within the image and snaps to the same request.
    const chart::Bounds panned{visible.west + 900.0, visible.south - 400.0, visible.east + 900.0,
                               visible.north - 400.0};
    expect(chart::noaaRasterCovers(padded, panned, 1280, 800), "Small pan left the padded NOAA image");
    const auto again = chart::padNoaaRaster({visible.west + 30.0, visible.south, visible.east + 30.0,
                                             visible.north}, 1280, 800);
    expect(again.width == padded.width && again.height == padded.height &&
               again.bounds.west == padded.bounds.west && again.bounds.north == padded.bounds.north,
           "Nearby views do not share the snapped NOAA request");

    // A pan past the padding, or a zoom, needs another image.
    const chart::Bounds far{visible.west + 6000.0, visible.south, visible.east + 6000.0, visible.north};
    expect(!chart::noaaRasterCovers(padded, far, 1280, 800), "Distant pan reused the NOAA image");
    const chart::Bounds zoomed{visible.west + 100.0, visible.south + 100.0, visible.east - 100.0,
                               visible.north - 100.0};
    expect(!chart::noaaRasterCovers(padded, zoomed, 1280, 800), "Zoomed view reused the NOAA image");

    // Without room in the limits the view is requested exactly.
    const chart::Bounds wide{-7930000.0, 5200000.0, -7930000.0 + 3840.0 * 4, 5200000.0 + 2160.0 * 4};
    const auto full = chart::padNoaaRaster(wide, 3840, 2160);
    expect(full.width == 3840 && full.height == 2160 && full.bounds.west == wide.west,
           "NOAA image padding exceeded the size limits");

    expect(chart::noaaRasterDensity(1) == 96 && chart::noaaRasterDensity(2) == 192 && chart::noaaRasterDensity(1.25) == 120,
           "NOAA image does not follow the scale of the window");
    expect(chart::noaaRasterDensity(0.7) == 96, "A reduced NOAA image also reduced its text");
}

void touch(const fs::path& path, std::chrono::hours age) {
    fs::create_directories(path.parent_path());
    if (!fs::exists(path)) std::ofstream(path) << "entry\n";
    fs::last_write_time(path, fs::file_time_type::clock::now() - age);
}

void testCachePruning(const fs::path& root) {
    using std::chrono::hours;
    const auto day = hours(24);
    const auto meshes = root / "meshes" / "s57-catalogue-3-test";
    const auto edition = [&](char digit) {
        return meshes / ("noaa-US5TEST-" + std::string(64, digit) + ".mesh");
    };
    touch(edition('a'), 3 * day);
    touch(edition('b'), hours(1));
    touch(meshes / "cell-used.mesh", hours(1));
    touch(meshes / "cell-unused.mesh", 10 * day);
    touch(meshes / "archive-unused" / "1.mesh", 10 * day);
    touch(meshes / "archive-unused" / "count", 10 * day);
    fs::last_write_time(meshes / "archive-unused", fs::file_time_type::clock::now() - 10 * day);
    touch(meshes / ".staging-old" / "ready" / "1.mesh", 2 * day);
    fs::last_write_time(meshes / ".staging-old", fs::file_time_type::clock::now() - 2 * day);
    touch(meshes / ".staging-new" / "ready" / "1.mesh", hours(0));
    touch(meshes / "noaa-US5TEST-" "lock-target.mesh.lock", hours(0));
    touch(root / "noaa" / "US5TEST.zip", 400 * day);
    touch(root / "noaa" / "US5TEST.zip.lock", 400 * day);
    touch(root / "noaa" / "US5GONE.zip.lock", 400 * day);
    touch(root / "portrayal" / "Signed101_PC_2.1.0.zip", 400 * day);
    touch(root / "portrayal" / "s101-0.0.0-atlas-v1-day.rgba", 400 * day);
    touch(root / "fingerprints" / "unused", 40 * day);
    touch(root / "fingerprints" / "used", hours(1));
    const auto terrain = root / chart::terrainStoreCacheDirectory / chart::normalizedTerrainDatabaseName;
    touch(terrain, 40 * day);
    touch(root / "world-relief-v1" / ".coarse.partial-1-2", 3 * day);
    touch(root / "relief-enc-v6" / "unused" / "observations", 40 * day);
    fs::last_write_time(root / "relief-enc-v6" / "unused", fs::file_time_type::clock::now() - 40 * day);
    touch(root / ".chart-cache-abcdef", 2 * day);

    expect(chart::current_portrayal_cache_file("Signed101_PC_2.1.0.zip"),
           "The portrayal catalogue download was not recognised as current");
    expect(!chart::current_portrayal_cache_file("s101-0.0.0-atlas-v1-day.rgba"),
           "An earlier portrayal atlas was recognised as current");

    // With fewer than 30 days of use recorded, only superseded and leftover entries go.
    const auto now = std::chrono::system_clock::now();
    const auto first = chart::pruneCache(root, now);
    expect(!fs::exists(edition('a')) && fs::exists(edition('b')), "A replaced NOAA edition's mesh was kept");
    expect(!fs::exists(meshes / ".staging-old") && fs::exists(meshes / ".staging-new"),
           "Staging leftovers were not pruned by age");
    expect(!fs::exists(root / ".chart-cache-abcdef") &&
               !fs::exists(root / "world-relief-v1" / ".coarse.partial-1-2"),
           "Staged cache files were left behind");
    expect(!fs::exists(root / "noaa" / "US5GONE.zip.lock") && fs::exists(root / "noaa" / "US5TEST.zip.lock") &&
               !fs::exists(meshes / "noaa-US5TEST-lock-target.mesh.lock"),
           "Orphaned lock files were not pruned");
    expect(fs::exists(meshes / "cell-unused.mesh") && fs::exists(root / "fingerprints" / "unused") &&
               fs::exists(root / "portrayal" / "s101-0.0.0-atlas-v1-day.rgba"),
           "Entries were pruned before 30 days of use were recorded");
    expect(first.entries == 6 && first.bytes > 0, "Pruning reported the wrong number of entries");
    expect(!chart::pruneCacheOncePerDay(root), "The cache was pruned twice on the same day");

    // Thirty days of use that never needed an entry make it unused.
    for (int offset = 1; offset < 30; ++offset) {
        chart::pruneCache(root, now + offset * day);
        expect(fs::exists(meshes / "cell-unused.mesh") == (offset < 29),
               "Entry pruning did not wait for 30 days of use");
    }
    expect(fs::exists(meshes / "cell-used.mesh") && fs::exists(edition('b')) &&
               fs::exists(root / "fingerprints" / "used"),
           "Entries used within the last 30 days of use were pruned");
    expect(!fs::exists(meshes / "archive-unused") && !fs::exists(root / "fingerprints" / "unused") &&
               !fs::exists(root / "relief-enc-v6" / "unused") &&
               !fs::exists(root / "portrayal" / "s101-0.0.0-atlas-v1-day.rgba"),
           "Unused cache entries were not pruned");
    expect(fs::exists(root / "noaa" / "US5TEST.zip") && fs::exists(root / "portrayal" / "Signed101_PC_2.1.0.zip") &&
               fs::exists(terrain),
           "Downloads or normalized terrain data were pruned");
    std::ifstream activity(root / ".cache-activity");
    std::size_t days = 0;
    for (std::string line; std::getline(activity, line);) ++days;
    expect(days == 30, "The cache activity list does not hold the last 30 days of use");
}

void testPendingGenerationCollection(const fs::path& root) {
    fs::create_directories(root);
    chart::InventoryStore inventory(root / "chart-inventory.sqlite");
    const auto bundles = root / chart::generationDirectory;
    const auto pending = bundles / std::string(64, '1');
    const auto unindexed = bundles / std::string(64, '2');
    const auto ledger = pending / "feature-stores" / std::string(64, '3');
    fs::create_directories(ledger.parent_path());
    std::ofstream(ledger) << (root / "missing-features.sqlite").string();
    fs::create_directories(unindexed);
    const auto stale = fs::file_time_type::clock::now() - std::chrono::hours(48);
    fs::last_write_time(pending, stale);
    fs::last_write_time(unindexed, stale);
    chart::pruneCache(root);
    expect(fs::is_regular_file(ledger), "An unavailable feature database lost its collection ledger");
    expect(!fs::exists(unindexed), "An abandoned bundle without indexed features was retained");
}

void testPreparedCacheQuota(const fs::path& root) {
    const auto meshes = root / "meshes" / "variant";
    fs::create_directories(meshes);
    fs::create_directories(root / "noaa");
    const auto held = meshes / "cell-locked.mesh";
    const auto oldest = meshes / "cell-old.mesh";
    const auto newest = meshes / "cell-new.mesh";
    const auto downloaded = root / "noaa" / "US5TEST.zip";
    std::ofstream(held) << "abcd";
    std::ofstream(oldest) << "abcd";
    std::ofstream(newest) << "abcd";
    std::ofstream(downloaded) << "source";
    const auto now = fs::file_time_type::clock::now();
    fs::last_write_time(held, now - std::chrono::hours(3));
    fs::last_write_time(oldest, now - std::chrono::hours(2));
    fs::last_write_time(newest, now - std::chrono::hours(1));
    std::stop_source stop;
    stop.request_stop();
    const auto interrupted = chart::trimChartCacheToBudget(root, 0, stop.get_token());
    expect(!interrupted.overBudget && interrupted.removed.entries == 0 && fs::exists(oldest) && fs::exists(newest),
           "Cancelled cache maintenance should leave entries for the next pass");
    const auto lock = held.string() + ".lock";
    const auto handle = ::open(lock.c_str(), O_CREAT | O_RDWR | O_CLOEXEC, 0600);
    expect(handle >= 0, "Cannot open prepared chart lock fixture");
    const bool locked = ::flock(handle, LOCK_EX | LOCK_NB) == 0;
    const auto result = chart::trimPreparedCharts(root, 8);
    ::close(handle);
    expect(locked && result.retainedBytes == 8 && result.removed.entries == 1 &&
               !fs::exists(oldest) && fs::exists(held) && fs::exists(newest) && fs::exists(downloaded),
           "Quota trimming should remove the oldest unlocked mesh and keep source files");
}

void testHardlinkedQuota(const fs::path& root) {
    fs::create_directories(root / "meshes");
    const auto mesh = root / "meshes" / "chart.mesh";
    const auto source = root / "retained";
    std::ofstream(mesh) << "abcd";
    fs::create_hard_link(mesh, source);
    const auto result = chart::trimChartCacheToBudget(root, 3);
    expect(!result.overBudget && result.retainedBytes == 4 && result.removed.entries == 1 &&
               result.removed.bytes == 0 && !fs::exists(mesh) && fs::is_regular_file(source),
           "Unlinking an alias must not report the remaining file's bytes as freed");
}

void testProtectedCacheQuota(const fs::path& root) {
    const auto mesh = root / "meshes" / "chart.mesh";
    const auto generation = root / chart::generationDirectory / std::string(64, 'a');
    const std::array protectedFiles{
        root / "noaa" / "US5TEST.zip",
        root / "relief-v1" / "etopo" / "12" / "100" / "200.nc",
        root / chart::terrainStoreCacheDirectory / chart::normalizedTerrainDatabaseName,
        generation / "source" / "source.zip",
        generation / chart::preparedMeshDirectory / "profile" / "chart.mesh",
    };
    constexpr std::string_view meshData = "mesh";
    constexpr std::string_view protectedData = "protected";
    for (const auto& path : protectedFiles) {
        fs::create_directories(path.parent_path());
        std::ofstream(path) << protectedData;
    }
    fs::create_directories(mesh.parent_path());
    std::ofstream(mesh) << meshData;

    const auto retained = meshData.size() + protectedFiles.size() * protectedData.size();
    const auto result = chart::trimChartCacheToBudget(root, meshData.size());
    expect(!result.overBudget && result.retainedBytes == retained && result.removed.entries == 0 &&
               fs::is_regular_file(mesh) && std::ranges::all_of(protectedFiles, [](const auto& path) {
                   return fs::is_regular_file(path);
               }),
           "Protected chart and relief data must not consume the disposable quota");

    const auto lock = mesh.string() + ".lock";
    const auto handle = ::open(lock.c_str(), O_CREAT | O_RDWR | O_CLOEXEC, 0600);
    expect(handle >= 0, "Cannot open disposable quota lock fixture");
    const bool locked = ::flock(handle, LOCK_EX | LOCK_NB) == 0;
    const auto blocked = chart::trimChartCacheToBudget(root, meshData.size() - 1);
    ::close(handle);
    expect(locked && blocked.overBudget && blocked.retainedBytes == retained && blocked.removed.entries == 0 &&
               fs::is_regular_file(mesh),
           "A locked disposable mesh above the quota must still be reported");
}

void testInlandNoticeMarks() {
    auto catalogue = std::make_shared<chart::PreparedCatalogue>();
    catalogue->rules.emplace("S100Scripting", R"(
        function CreateScaledDecimal(value, scale)
            return { value = value, scale = scale }
        end
        return {}
    )");
    catalogue->rules.emplace("SNDFRM04", "return {}");
    chart::PortrayalAtlas atlas;
    atlas.prepared = catalogue;
    atlas.symbols.emplace("NOTMRK01", chart::AtlasSymbol{14, 14, 7, 7, 0.1F, 0, 0.2F, 1});
    atlas.symbols.emplace("NOTMRK02", chart::AtlasSymbol{14, 14, 7, 7, 0.3F, 0, 0.4F, 1});
    atlas.symbols.emplace("NOTMRK03", chart::AtlasSymbol{14, 14, 7, 7, 0.5F, 0, 0.6F, 1});

    chart::EncScene scene;
    for (unsigned function = 1; function <= 6; ++function) {
        scene.points.push_back({0, 0, "NOTMRK", {{"fnctnm", std::to_string(function)}, {"SCAMIN", "22000"}}});
        scene.points.back().source_record = function;
    }
    std::vector<chart::SymbolInstance> symbols;
    const auto stats = chart::portray(scene, atlas, symbols, {}, false, true);
    expect(stats.mapped_points == 5 && stats.unsupported_points == 1 && stats.rule_errors == 0 &&
           symbols.size() == 5, "Known Inland notice functions must render without maritime rules");
    for (const auto& symbol : symbols) {
        const auto expected = symbol.source_record == 1 ? 0.1F : (symbol.source_record <= 3 ? 0.3F : 0.5F);
        expect(symbol.u0 == expected && symbol.max_scale == 22'000 &&
               symbol.layout_kind == chart::LayoutKind::aid,
               "Notice glyphs must keep their encoded scale and identify their source record");
    }
    expect(symbols.back().source_record == 1, "Co-located prohibitions must paint above other notices");
}

void testCatalogueVisibilityMetadata(const fs::path& directory) {
    auto catalogue = std::make_shared<chart::PreparedCatalogue>();
    catalogue->rules.emplace("S100Scripting", R"(
        function CreateScaledDecimal(value, scale) return {Value = value, Scale = scale} end
        return {}
    )");
    catalogue->rules.emplace("SNDFRM04", "return {}");
    catalogue->patterns.emplace("TEST.xml",
        R"(<symbolFill><v1><x>3</x><y>0</y></v1><v2><x>1</x><y>6</y></v2><symbol reference="TEST"/></symbolFill>)");
    std::array<std::future<chart::Chart1Patterns>, 4> jobs;
    for (auto& job : jobs) {
        job = std::async(std::launch::async, [catalogue] { return chart::read_chart1_patterns(catalogue, {}); });
    }
    auto first = jobs.front().get();
    first.runtimeDepthUnits = true;
    for (std::size_t i = 1; i < jobs.size(); ++i) {
        const auto next = jobs[i].get();
        expect(next.definitions == first.definitions && next.parsed().fills.at("TEST").repeat_y == 6 &&
               next.geometry_portrayal != first.geometry_portrayal && !next.runtimeDepthUnits,
               "Concurrent portrayal jobs must share only immutable pattern definitions");
    }
    catalogue->rules.emplace("CardinalBuoy", R"(
        function CardinalBuoy(feature, portrayal, context)
            portrayal:AddInstructions('ViewingGroup:27010;ScaleMinimum:20000;PointInstruction:BOYCAR01')
            if feature.topmark then
                portrayal:AddInstructions('ScaleMinimum:0;PointInstruction:TOPMAR01')
            end
        end
    )");
    catalogue->rules.emplace("Wreck", R"(
        function Wreck(feature, portrayal, context)
            portrayal:AddInstructions('ViewingGroup:14010;ScaleMinimum:' .. scaminInfinite .. ';PointInstruction:ISODGR01')
        end
    )");
    catalogue->rules.emplace("LightSectored", R"(
        function LightSectored(feature, portrayal, context)
            portrayal:AddInstructions('ViewingGroup:27070;ArcByRadius:0,0,26,10,20')
            portrayal:SimpleLineStyle('solid', 0.64, 'CHBLK')
            portrayal:AddInstructions('LineInstruction:_simple_')
            portrayal:AddInstructions('AugmentedRay:GeographicCRS,10,LocalCRS,25;LineInstruction:_simple_')
            portrayal:AddInstructions('AugmentedRay:GeographicCRS,30,GeographicCRS,1852;LineInstruction:_simple_')
        end
    )");
    catalogue->rules.emplace("LightAllAround", R"(
        function LightAllAround(feature, portrayal, context)
            portrayal:AddInstructions('PointInstruction:LIGHTS01')
        end
    )");
    chart::PortrayalAtlas atlas;
    atlas.prepared = catalogue;
    atlas.colors = chart::PaletteColors::tokens(paletteStylesheet(20));
    for (const auto* glyph : {"BOYCAR01", "TOPMAR01", "ISODGR01", "LIGHTS01"}) {
        atlas.symbols.emplace(glyph, chart::AtlasSymbol{14, 14, 7, 7, 0.1F, 0, 0.2F, 1});
    }
    chart::EncScene scene;
    scene.points.push_back({0, 0, "BOYCAR", {{"LNAM", "buoy"}, {"SCAMIN", "60000"}}});
    scene.points.back().source_record = 1;
    scene.points.push_back({0, 0, "TOPMAR", {{"TOPSHP", "1"}, {"SCAMIN", "45000"}}});
    scene.points.back().source_record = 2;
    scene.points.push_back({0, 0, "LIGHTS", {{"LNAM", "light"}, {"CATLIT", "1"}, {"SECTR1", "10"}, {"SECTR2", "30"},
        {"PORTRAYAL_ASSOCIATED_SUPPORT", "buoy"}}});
    scene.points.back().source_record = 3;
    scene.points.push_back({10, 10, "WRECKS", {{"SCAMIN", "4000"}}});
    scene.points.back().source_record = 4;
    std::vector<chart::SymbolInstance> symbols;
    const auto stats = chart::portray(scene, atlas, symbols, {}, false, true);
    expect(stats.rule_errors == 0 && symbols.size() == 4, "Related point preparation lost an anchor or mark");
    const auto get = [&](std::uint32_t record) -> const chart::SymbolInstance& {
        const auto symbol = std::ranges::find(symbols, record, &chart::SymbolInstance::source_record);
        expect(symbol != symbols.end(), "Prepared point glyph lost its exact source record");
        return *symbol;
    };
    const auto& body = get(1);
    const auto& topmark = get(2);
    const auto& flare = get(3);
    const auto& wreck = get(4);
    expect(body.visibility.sourceScale == 60'000 && body.visibility.ruleScale == 20'000 && body.max_scale == 20'000 &&
           topmark.visibility.sourceScale == 45'000 && topmark.visibility.parent == body.visibility.feature &&
           topmark.visibility.feature != body.visibility.feature && topmark.layout_group != body.layout_group,
           "The topmark lost its own producer scale or ability to follow its controlling primary symbol");
    expect(flare.visibility.parent == body.visibility.feature && !scene.pointRuns.empty() &&
           scene.pointRuns.size() < scene.triangles.size() / 3 &&
           scene.pointRuns.back().first + scene.pointRuns.back().count == scene.triangles.size() / 3 &&
           std::ranges::all_of(scene.pointRuns, [&](const auto& run) {
               const auto& geometry = run.visibility;
               return geometry.dependentGeometry && geometry.parent == flare.visibility.feature;
           }), "Related light geometry had no shared local flare anchor");
    expect(std::ranges::all_of(scene.pointRuns, [&](const auto& run) {
               const auto& controller = run.controller;
               return controller.anchor == chart::Point{flare.x, flare.y} && controller.visibility == flare.visibility &&
                   controller.support == body.visibility;
           }), "Light sectors lost the flare's source rules, anchor, or support identity during preparation");
    expect(wreck.visibility.mandatory && wreck.visibility.ruleOverridesSource && wreck.visibility.sourceScale == 4000 &&
           wreck.max_scale == 0, "Catalogue Display Base exception lost its encoded source scale or stayed bounded");

    chart::CatalogueMarkSpool spool(directory, {});
    for (const auto& run : scene.pointRuns) {
        spool.appendLightQuads(3, std::span(scene.triangles).subspan(3 * run.first, 3 * run.count),
                               run.visibility, run.controller, run.displayAnchor);
    }
    std::size_t replayed = 0;
    std::size_t figures = 0;
    spool.replayLightQuads([&](auto quad, const auto& visibility, const auto& controller, const auto& anchor) {
        expect(visibility.parent == flare.visibility.feature && controller == scene.pointRuns.front().controller,
               "Light stroke staging lost the parent or its controlling mark");
        replayed += quad.size();
        if (anchor) {
            // The arc radius is 26 mm and the local leg 25 mm, on any chart.
            for (const auto& v : chart::lightFigure(quad, *anchor, 50)) {
                const auto distance = std::hypot(v.offsetX, v.offsetY) / chart::portrayal_pixels_per_mm;
                expect(chart::isDisplayFigure(v) && v.x == flare.x && v.y == flare.y && v.offsetScale == -50 &&
                       v.v == chart::minimumLightFigureScale && v.rgba == quad[0].color && distance < 26.33,
                       "A light ring or short sector leg lost its display size or its light");
                figures += distance > 25.67;
            }
            return;
        }
        const auto pen = chart::lightStroke(quad, 2.0);
        for (std::size_t i = 0; i < pen.size(); ++i) {
            const auto& v = pen[i];
            expect(quad[i].source_record == 3 && v.offsetScale < 0 && v.rgba == quad[i].color &&
                   std::abs(std::hypot(v.offsetX, v.offsetY) - 0.32 * chart::portrayal_pixels_per_mm) < 0.001,
                   "A sector lost its attribution or exceeded its reference pen width");
            expect(std::abs(v.x - v.offsetX * v.offsetScale / 2 - quad[i].x) < 0.001 &&
                   std::abs(v.y - v.offsetY * v.offsetScale / 2 - quad[i].y) < 0.001,
                   "A sector moved at natural scale or lost its radial end normals");
        }
    }, {});
    expect(replayed == scene.triangles.size(), "Light staging split an arc segment");
    // Seven arc segments. The ray to the nominal range keeps its map length.
    expect(figures == 42 && !scene.pointRuns.back().displayAnchor && scene.pointRuns.front().displayAnchor,
           "Light geometry confused display millimetres with map distances");

    chart::EncScene motifs;
    auto motif = chart::EncPoint{0, 0, "NEWOBJ", {}, chart::EncMotif{"TEST", 12, 45, {}}};
    atlas.symbols.emplace("TEST", chart::AtlasSymbol{12, 8, 6, 4, 0.1F, 0, 0.2F, 1});
    motifs.points.push_back(motif);
    motif.motif->clip = chart::ChartBounds{-5, -5, 5, 5};
    motifs.points.push_back(motif);
    symbols.clear();
    chart::portray(motifs, atlas, symbols, {}, false, true);
    expect(symbols.size() == 2 && symbols.front().layer == chart::ChartLayer::symbols &&
           symbols.front().world_units_per_pixel > 0 && symbols.front().width < 12 &&
           symbols.back().layer == chart::ChartLayer::contours &&
           symbols.back().world_units_per_pixel == -symbols.front().world_units_per_pixel,
           "Bound only line motifs and preserve geographic clipping for area fills");
    symbols.clear();
    chart::portray(motifs, atlas, symbols, {}, false, false);
    expect(symbols.size() == 2 && symbols.back().world_units_per_pixel > 0,
           "Printed motifs must retain their original map scale");
}

void testCommunityCaptions() {
    auto catalogue = std::make_shared<chart::PreparedCatalogue>();
    catalogue->rules.emplace("S100Scripting", R"(
        function CreateScaledDecimal(value, scale) return {Value = value, Scale = scale} end
        return {}
    )");
    catalogue->rules.emplace("SNDFRM04", "return {}");
    catalogue->rules.emplace("SeabedArea", R"(
        function SeabedArea(feature, portrayal, context)
            assert(feature.surfaceCharacteristics[1].natureOfSurface == 1)
            assert(feature.surfaceCharacteristics[2].natureOfSurface == 4)
            portrayal:AddTextInstruction('M S', 25, 24, 34010, 12)
        end
    )");
    catalogue->rules.emplace("LandElevation", R"(
        function LandElevation(feature, portrayal, context)
            portrayal:AddInstructions('PointInstruction:POSGEN04;LocalOffset:3.51,0')
            portrayal:AddTextInstruction('354 m', 28, 24, 32010, 12)
        end
    )");
    catalogue->rules.emplace("MooringArea", R"(
        function MooringArea(feature, portrayal, context)
            assert(feature.categoryOfMooringArea[2] == 2)
            portrayal:AddInstructions('PointInstruction:MOORTEST')
        end
    )");
    chart::PortrayalAtlas atlas;
    atlas.prepared = catalogue;
    const chart::AtlasSymbol glyph{8, 10, 0, 0, 0, 0, 1, 1, 8};
    for (const auto code : std::u32string_view(U"M S354m")) atlas.symbols.emplace(chart::chart1_glyph_name(code, false), glyph);
    atlas.symbols.emplace("MOORTEST", glyph);
    atlas.symbols.emplace("OSMPEAK", chart::AtlasSymbol{9, 8, 4.5, 4, .2F, .3F, .4F, .5F});
    chart::EncScene scene;
    scene.points.push_back({0, 0, "SBDARE", {{"NATSUR", "1,4"}}});
    scene.points.push_back({5, 5, "LNDELV", {{"ELEVAT", "353.6"}}});
    scene.points.push_back({0, 0, "MooringArea", {{"categoryOfMooringArea", "1,2"}}});
    scene.points.back().s101_type = "MooringArea";
    unsigned record{};
    for (auto& point : scene.points) {
        point = nativeMark(point);
        point.source_record = ++record;
        point.attributes.emplace_back("PORTRAYAL_OSEA", "1");
    }
    std::vector<chart::SymbolInstance> symbols;
    const auto stats = chart::portray(scene, atlas, symbols, {}, false, true);
    expect(stats.rule_errors == 0 && stats.mapped_points == 3 && symbols.size() == 8 &&
           std::ranges::count_if(symbols, [](const auto& s) {
               return s.source_record == 2 && s.layout_rank == -353.6F && !s.layout_movable &&
                      s.visibility.ruleScale == 65000;
           }) == 1 && std::ranges::all_of(symbols, [](const auto& s) {
               return s.layout_movable == (s.source_record != 3 && s.layout_rank != -353.6F);
           }), "Seabed and elevation text must be able to clear fixed community marks");
}

void testCatalogueDepthAnnotations() {
    using chart::SoundingUnit;
    auto catalogue = std::make_shared<chart::PreparedCatalogue>();
    catalogue->rules.emplace("S100Scripting", R"(
        local decimal = {}
        function decimal:ToNumber() return self.Value / 10 ^ self.Scale end
        function CreateScaledDecimal(value, scale)
            return setmetatable({Value = value, Scale = scale}, {
                __index = decimal,
                __le = function(a, b) return a:ToNumber() <= b:ToNumber() end,
            })
        end
        function EncodeString(value, format)
            if type(value) == 'table' then value = value:ToNumber() end
            return string.format(format or '%s', value)
        end
        return {}
    )");
    catalogue->rules.emplace("SNDFRM04", R"(
        function SNDFRM04(feature, portrayal, context, point, depth)
            local prefix = depth <= context.SafetyDepth and 'SOUNDS' or 'SOUNDG'
            return {prefix .. math.floor(depth:ToNumber() + 0.5)}, 0
        end
    )");
    catalogue->rules.emplace("Wreck", R"(
        function Wreck(feature, portrayal, context)
            portrayal:AddInstructions('PointInstruction:DANGER02')
            local symbols = SNDFRM04(feature, portrayal, context, nil, feature.valueOfSounding)
            for _, symbol in ipairs(symbols) do portrayal:AddInstructions('PointInstruction:' .. symbol) end
        end
    )");
    catalogue->rules.emplace("DredgedArea", R"(
        function DredgedArea(feature, portrayal, context)
            local depth = EncodeString(feature.depthRangeMinimumValue, '%gm')
            portrayal:AddTextInstruction(EncodeString(depth .. ' (2026)', '%s'))
            portrayal:AddTextInstruction(EncodeString('Port 6'))
        end
    )");
    catalogue->rules.emplace("SAFCON01", R"(
        function SAFCON01(context, depth)
            return {'PointInstruction:SAFCON' .. math.floor(depth:ToNumber() + 0.5)}
        end
    )");
    catalogue->rules.emplace("DepthContour", R"(
        require 'SAFCON01'
        function DepthContour(feature, portrayal, context)
            portrayal:AddInstructions('SimpleLineStyle:solid,0.64,DEPSC')
            for _, instruction in ipairs(SAFCON01(context, feature.valueOfDepthContour)) do
                portrayal:AddInstructions(instruction)
            end
        end
    )");
    chart::PortrayalAtlas atlas;
    atlas.prepared = catalogue;
    atlas.symbols.emplace("SOUNDS6", chart::AtlasSymbol{10, 10, 5, 5, 0.1F, 0, 0.2F, 1});
    atlas.symbols.emplace("SOUNDS20", chart::AtlasSymbol{10, 10, 5, 5, 0.3F, 0, 0.4F, 1});
    atlas.symbols.emplace("SOUNDS3", chart::AtlasSymbol{10, 10, 5, 5, 0.5F, 0, 0.6F, 1});
    atlas.symbols.emplace("DANGER02", chart::AtlasSymbol{14, 14, 7, 7, 0.7F, 0, 0.8F, 1});
    chart::PortrayalSettings settings;
    settings.safety_depth = 8;
    chart::EncScene scene;
    scene.points.push_back({0, 0, "WRECKS", {{"VALSOU", "6"}}});
    scene.points.back().source_record = 1;
    std::vector<chart::SymbolInstance> symbols;
    const auto stats = chart::portray(scene, atlas, symbols, settings, false, true);
    expect(stats.rule_errors == 0 && stats.missing_symbols == 0 && symbols.size() == 4,
           "Catalogue wreck portrayal must emit its mark and three depth numerals in the original safety class");
    expect(std::ranges::all_of(symbols, [](const auto& symbol) { return symbol.layout_rank == 6.0F; }),
           "A hazard's mark and depth must carry its charted depth in metres");
    const auto danger = [](const char* acronym, std::vector<std::pair<std::string, std::string>> attributes) {
        chart::EncPoint point{0, 0, acronym};
        for (auto& [name, value] : attributes) point.attributes.emplace_back(std::move(name), std::move(value));
        return chart::classifyHazardRank(point);
    };
    const auto awash = danger("UWTROC", {{"WATLEV", "5"}});
    const auto unknown = danger("OBSTRN", {{"WATLEV", "3"}});
    const auto drying = danger("UWTROC", {{"WATLEV", "4"}, {"VALSOU", "-1.2"}});
    const auto shoal = danger("OBSTRN", {{"VALSOU", "2"}});
    const auto deep = danger("OBSTRN", {{"VALSOU", "4.5"}});
    const auto clearWreck = danger("WRECKS", {{"CATWRK", "1"}});
    expect(awash && unknown && drying && shoal && deep && clearWreck && *drying < *awash && *awash < *unknown &&
               *unknown < *shoal && *shoal < *deep && *deep < *clearWreck && !danger("BOYLAT", {{"VALSOU", "2"}}),
           "Hazards must rank exposed marks, then unknown depths, then shallower depths first");
    constexpr std::array expected{0.1F, 0.3F, 0.5F, 0.7F};
    std::array<bool, expected.size()> emitted{};
    for (const auto& symbol : symbols) {
        const auto index = static_cast<unsigned>(symbol.soundingUnit);
        expect(symbol.layer == chart::ChartLayer::symbols && symbol.source_record == 1 &&
               symbol.u0 == expected.at(index) && !emitted.at(index),
               "Catalogue wreck glyph, layer, or source record did not match its depth unit");
        emitted[index] = true;
    }

    chart::S101GeometryPortrayal geometry(catalogue, settings);
    chart::EncPoint channel{0, 0, "DRGARE", {{"DRVAL1", "6"}}};
    channel.s101_type = "DredgedArea";
    channel = nativeMark(channel);
    const chart::EncPoint contour{0, 0, "DEPCNT", {{"VALDCO", "6"}}};
    const std::array units{SoundingUnit::metres, SoundingUnit::feet, SoundingUnit::fathoms};
    const std::array labels{"6m (2026)", "19.7 ft (2026)", "3.3 fathoms (2026)"};
    const std::array contourCommands{"PointInstruction:SAFCON6", "PointInstruction:SAFCON20",
                                     "PointInstruction:SAFCON3"};
    for (std::size_t index = 0; index < units.size(); ++index) {
        bool hasDepth = false;
        const auto channelCommands = geometry.commands(channel, 3, units[index], &hasDepth);
        expect(hasDepth && std::ranges::any_of(channelCommands, [&](const auto& command) {
            return command.ends_with(labels[index]);
        }) && std::ranges::find(channelCommands, "TextInstruction:Port 6") != channelCommands.end(),
            "Dredged depth must use the selected units while retaining its date and other text");
        const auto commands = geometry.commands(contour, 2, units[index]);
        expect(std::ranges::find(commands, contourCommands[index]) != commands.end() &&
               std::ranges::find(commands, "SimpleLineStyle:solid,0.64,DEPSC") != commands.end(),
               "Contour numerals must use the selected units while retaining the metric safety line");
    }
}

int main(int argc, char** argv) {
    if (argc != 1) {
        if (argc != 4 || std::string_view(argv[1]) != "--benchmark-mesh") {
            std::cerr << "Usage: chart-tests [--benchmark-mesh write|full|viewport FILE]\n";
            return 1;
        }
        try {
            benchmarkMeshPaging(argv[2], argv[3]);
            return 0;
        } catch (const std::exception& error) {
            std::cerr << error.what() << '\n';
            return 1;
        }
    }
    std::string temp = (fs::temp_directory_path() / "chart-tests-XXXXXX").string();
    if (::mkdtemp(temp.data()) == nullptr) {
        return 1;
    }
    int result = 0;
    try {
        testScaleVisibilityPolicy();
        testChartDisplay();
        testBasicDepthAnnotations(temp);
        testInlandNoticeMarks();
        testCatalogueVisibilityMetadata(temp);
        testCatalogueDepthAnnotations();
        testCommunityCaptions();
        testNavigation();
        testReliefTiltHysteresis();
        testReliefDisabled();
        testOrientation();
        testDaylight();
        testNoaaRasterPadding();
        testPaletteTokens();
        testNoaaSession(fs::path(temp) / "session");
        fs::create_directory(fs::path(temp) / "cache");
        testNonregularCache(fs::path(temp) / "nonregular.mesh");
        testCache(fs::path(temp) / "cache" / "cache.mesh");
        testMeshPaging(fs::path(temp) / "cache" / "paged.mesh");
        testMeshBlocks(fs::path(temp) / "cache" / "blocks.mesh");
        testMeshQuads(fs::path(temp) / "cache" / "quads.mesh");
        testStreamedMeshVerification(fs::path(temp) / "cache" / "verified.mesh");
        testStreamedMeshPublication(fs::path(temp) / "cache" / "streamed.mesh");
        testTileSpoolCoalescing(fs::path(temp) / "cache");
        testStagedCatalogueAttribution(fs::path(temp) / "cache");
        testCompactPages(fs::path(temp) / "quad.mesh");
        testSharedVertices(fs::path(temp) / "shared.mesh");
        testNoaaArea(fs::path(temp));
        testLocalViewportInventory(fs::path(temp) / "local");
        testNoaaPrefetch(fs::path(temp) / "prefetch");
        testInteractiveRanking(fs::path(temp) / "interactive-rank");
        testTinyDownloadRadius(fs::path(temp) / "tiny-download-radius");
        testOfflineCoverage(fs::path(temp) / "offline");
        testCachePruning(fs::path(temp) / "pruning");
        testHardlinkedQuota(fs::path(temp) / "hardlinks");
        testPreparedCacheQuota(fs::path(temp) / "quota");
        testProtectedCacheQuota(fs::path(temp) / "protected-quota");
        testPendingGenerationCollection(fs::path(temp) / "pending-collection");
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        result = 1;
    }
    fs::remove_all(temp);
    return result;
}
