/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "enc/enc_signals.hpp"
#include "portrayal/scene.hpp"

#include <ogr_feature.h>

#include <array>
#include <initializer_list>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

namespace {

void defineFields(OGRFeatureDefn& definition,
                  std::initializer_list<std::pair<const char*, OGRFieldType>> types) {
    // Features retain a reference to the test definition while they are alive.
    definition.Reference();
    for (const auto& [name, type] : types) {
        const OGRFieldDefn field(name, type);
        definition.AddFieldDefn(&field);
    }
}

void requireEqual(std::string_view expected, std::string_view actual) {
    if (expected != actual) {
        throw std::runtime_error("expected " + std::string(expected) + ", got " + std::string(actual));
    }
}

void lights() {
    OGRFeatureDefn definition("LIGHTS");
    defineFields(definition, {{"LITCHR", OFTInteger}, {"COLOUR", OFTStringList},
                              {"SIGGRP", OFTString}, {"SIGPER", OFTReal}, {"HEIGHT", OFTReal}, {"VALNMR", OFTReal},
                              {"CATLIT", OFTStringList}, {"STATUS", OFTIntegerList}});
    OGRFeature light(&definition);
    const char* green[]{"4", nullptr};
    const char* whiteRed[]{"1", "3", nullptr};

    requireEqual("", chart::encLightCode(light));
    light.SetField("LITCHR", 2);
    light.SetField("COLOUR", green);
    light.SetField("SIGGRP", "(1)");
    light.SetField("SIGPER", 2.5);
    requireEqual("Fl(1)G 2.5s", chart::encLightCode(light));

    light.SetField("LITCHR", 25);
    light.SetField("COLOUR", whiteRed);
    light.SetField("SIGGRP", "(6)(1)");
    light.SetField("SIGPER", 15.0);
    requireEqual("Q(6)+LFl(1)WR 15s", chart::encLightCode(light));

    light.SetField("LITCHR", 13);
    light.SetField("SIGGRP", "()(2+3)");
    requireEqual("FFl(2+3)WR 15s", chart::encLightCode(light));

    light.SetField("LITCHR", 14);
    light.SetField("SIGGRP", "(2)(1)");
    requireEqual("Fl(2)+LFl(1)WR 15s", chart::encLightCode(light));

    light.SetField("LITCHR", 16);
    light.SetField("SIGGRP", "()(3)");
    requireEqual("FLFl(3)WR 15s", chart::encLightCode(light));

    light.SetField("LITCHR", 12);
    light.SetField("SIGGRP", "(AA)");
    light.SetField("SIGPER", 6.25);
    light.SetField("HEIGHT", 12.5);
    light.SetField("VALNMR", 7.0);
    int occasional[]{2};
    light.SetField(light.GetFieldIndex("STATUS"), 1, occasional);
    requireEqual("Mo(AA)WR 6.25s 12.5m 7M (occas)", chart::encLightCode(light));

    light.SetField("COLOUR", green);
    light.SetField("LITCHR", 1);
    light.SetField("SIGGRP", "(1)");
    light.SetFieldNull(light.GetFieldIndex("SIGPER"));
    light.SetFieldNull(light.GetFieldIndex("VALNMR"));
    light.SetFieldNull(light.GetFieldIndex("STATUS"));
    light.SetField("HEIGHT", 0.0);
    requireEqual("F G 0m", chart::encLightCode(light));
    light.SetField("HEIGHT", -3.0);
    requireEqual("F G", chart::encLightCode(light));

    const char* invalidColors[]{"0", "15", "4grey", nullptr};
    light.SetField("LITCHR", 42);
    light.SetField("COLOUR", invalidColors);
    light.SetField("SIGGRP", "(2)(!");
    light.SetField("SIGPER", std::numeric_limits<double>::infinity());
    requireEqual("", chart::encLightCode(light));
}

void fogSignals() {
    OGRFeatureDefn definition("FOGSIG");
    defineFields(definition, {{"CATFOG", OFTInteger}, {"SIGGRP", OFTString},
                              {"SIGPER", OFTReal}, {"SIGGEN", OFTInteger}});
    OGRFeature fog(&definition);
    requireEqual("", chart::encFogSignalCode(fog));

    fog.SetField("CATFOG", 9);
    fog.SetField("SIGGEN", 2);
    requireEqual("Gong", chart::encFogSignalCode(fog));

    fog.SetField("CATFOG", 10);
    fog.SetField("SIGGEN", 1);
    fog.SetField("SIGGRP", "1");
    fog.SetField("SIGPER", 13.0);
    requireEqual("Horn(1) 13s", chart::encFogSignalCode(fog));

    fog.SetField("CATFOG", 3);
    fog.SetField("SIGGRP", "(N)");
    fog.SetField("SIGPER", 60.0);
    requireEqual("Siren Mo(N) 60s", chart::encFogSignalCode(fog));

    fog.SetField("CATFOG", 51);
    fog.SetField("SIGGEN", 3);
    fog.SetFieldNull(fog.GetFieldIndex("SIGGRP"));
    fog.SetFieldNull(fog.GetFieldIndex("SIGPER"));
    requireEqual("Fog Sig (man)", chart::encFogSignalCode(fog));
}

void pointFogSignals() {
    const auto code = [](std::vector<std::pair<std::string, std::string>> attributes, bool native = false) {
        chart::EncPoint point{0, 0, "FOGSIG", std::move(attributes)};
        point.native_s101 = native;
        return chart::encFogSignalCode(point);
    };
    requireEqual("", code({}));
    requireEqual("Horn(2) 20s (man)",
                 code({{"CATFOG", " 10 "}, {"SIGGRP", " (2) "}, {"SIGPER", " 20.0 "}, {"SIGGEN", "(1:3)"}}));
    requireEqual("Siren Mo(N) 60s", code({{"CATFOG", "3"}, {"SIGGRP", " (N) "}, {"SIGPER", "60"}}));
    requireEqual("", code({{"CATFOG", "42"}, {"SIGGRP", "(2+)"}, {"SIGPER", "Infinity"}, {"SIGGEN", "3bad"}}));
    requireEqual("Horn(2)(1) 30s", code({{"categoryOfFogSignal", "10"}, {"signalGroup[1]", "2"},
                                         {"signalGroup[2]", "1"}, {"signalPeriod", "30"}}, true));
}

// The label comes out the same from the normalized attributes of a light.
void normalizedLights() {
    using List = std::vector<std::string>;
    using Attributes = std::vector<chart::FeatureAttribute>;
    const auto code = [](const Attributes& attributes) { return chart::encLightCode(attributes); };
    requireEqual("", code({}));
    // Like the labels on the chart, without the group of a single flash.
    requireEqual("Fl G 2.5s 8m 5M", code({{"rhythmOfLight.lightCharacteristic", std::int64_t(2)}, {"colour", List{"4"}},
                                          {"rhythmOfLight.signalGroup", List{"(1)"}}, {"rhythmOfLight.signalPeriod", 2.5},
                                          {"height", 8.}, {"valueOfNominalRange", 5.}}));
    for (const auto& [group, text] : {std::pair{"(2)", "Fl(2)"}, {"3", "Fl(3)"}, {"()", "Fl"}})
        requireEqual(text, code({{"rhythmOfLight.lightCharacteristic", std::int64_t(2)}, {"rhythmOfLight.signalGroup", std::string(group)}}));
    requireEqual("Q(6)+LFl(1)", code({{"rhythmOfLight.lightCharacteristic", std::int64_t(25)}, {"rhythmOfLight.signalGroup", std::string("(6)(1)")}}));
    requireEqual("Aero F R (priv)", code({{"rhythmOfLight.lightCharacteristic", std::int64_t(1)}, {"colour", List{"3"}},
                                          {"categoryOfLight", List{"5"}}, {"status", List{"8"}}}));
    // The first characteristic stands for the sectors. Their ranges differ, so none is right for all.
    requireEqual("Iso WR 6s 12m", code({{"sectorCharacteristics[1].rhythmOfLight.lightCharacteristic", std::int64_t(7)},
                                        {"sectorCharacteristics[1].rhythmOfLight.signalPeriod", 6.},
                                        {"sectorCharacteristics[1].lightSector[1].colour", List{"1"}},
                                        {"sectorCharacteristics[1].lightSector[1].valueOfNominalRange", 9.},
                                        {"sectorCharacteristics[1].lightSector[2].colour", List{"3"}},
                                        {"sectorCharacteristics[1].lightSector[2].valueOfNominalRange", 6.},
                                        {"sectorCharacteristics[2].lightSector[1].colour", List{"4"}}, {"height", 12.}}));
}

} // namespace

int main() {
    try {
        lights();
        normalizedLights();
        fogSignals();
        pointFogSignals();
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
