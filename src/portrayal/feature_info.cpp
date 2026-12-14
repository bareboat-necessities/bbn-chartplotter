/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "portrayal/feature_info.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <ostream>

namespace chart {
namespace {

using namespace std::string_view_literals;

struct FieldLabel {
    std::string_view code;
    std::string_view label;
    std::string_view unit{};
};

constexpr FieldLabel labels[] = {
    {"BOYSHP", "Buoy shape"}, {"CATFOG", "Fog signal category"}, {"CATLIT", "Light category"},
    {"COLOUR", "Colour"}, {"COLPAT", "Colour pattern"}, {"DATEND", "End date"},
    {"DATSTA", "Start date"}, {"DRVAL1", "Minimum depth", " m"}, {"DRVAL2", "Maximum depth", " m"},
    {"HEIGHT", "Height", " m"}, {"INFORM", "Information"}, {"LITCHR", "Light characteristic"},
    {"LNAM", "Feature identifier"}, {"LNAM_REFS", "Related feature identifiers"},
    {"OBJNAM", "Name"}, {"ORIENT", "Orientation", " deg"}, {"PEREND", "Periodic end date"},
    {"PERSTA", "Periodic start date"}, {"QUASOU", "Sounding quality"}, {"SCAMIN", "Minimum display scale"},
    {"SECTR1", "Sector start", " deg"}, {"SECTR2", "Sector end", " deg"},
    {"SIGGEN", "Signal generation"}, {"SIGGRP", "Signal group"}, {"SIGPER", "Signal period", " s"},
    {"SIGSEQ", "Signal sequence"}, {"SORDAT", "Source date"}, {"SORIND", "Source indication"},
    {"STATUS", "Status"}, {"TECSOU", "Sounding technique"},
    {"VALDCO", "Contour depth", " m"}, {"VALMXR", "Maximum range", " NM"},
    {"VALNMR", "Nominal range", " NM"}, {"VALSOU", "Known depth", " m"},
};

// S-57 object catalogue enumerations used by the most common aids to navigation.
constexpr std::array fog{"", "explosive", "diaphone", "siren", "nautophone", "reed",
                         "tyfon", "bell", "whistle", "gong", "horn"};
constexpr std::array generation{"", "automatic", "wave-actuated", "manual", "wind-actuated"};
constexpr std::array colours{"", "white", "black", "red", "green", "blue", "yellow", "grey",
                             "brown", "amber", "violet", "orange", "magenta", "pink"};
constexpr std::array light{
    "", "fixed", "flashing", "long-flashing", "quick-flashing", "very quick-flashing",
    "ultra quick-flashing", "isophased", "occulting", "interrupted quick-flashing",
    "interrupted very quick-flashing", "interrupted ultra quick-flashing", "Morse",
    "fixed and flashing", "flash and long-flash", "occulting and flash", "fixed and long-flash",
    "alternating occulting", "alternating long-flash", "alternating flash", "group alternating",
    "", "", "", "", "quick-flash plus long-flash", "very quick-flash plus long-flash",
    "ultra quick-flash plus long-flash", "alternating", "fixed and alternating flashing",
};

constexpr std::pair<std::string_view, std::string_view> names[] = {
    {"ACHARE", "Anchorage area"}, {"BCNCAR", "Cardinal beacon"}, {"BCNISD", "Isolated danger beacon"},
    {"BCNLAT", "Lateral beacon"}, {"BCNSAW", "Safe water beacon"}, {"BCNSPP", "Special purpose beacon"},
    {"BOYCAR", "Cardinal buoy"}, {"BOYINB", "Installation buoy"}, {"BOYISD", "Isolated danger buoy"},
    {"BOYLAT", "Lateral buoy"}, {"BOYSAW", "Safe water buoy"}, {"BOYSPP", "Special purpose buoy"},
    {"BRIDGE", "Bridge"}, {"COALNE", "Coastline"}, {"DEPARE", "Depth area"}, {"DEPCNT", "Depth contour"},
    {"DRGARE", "Dredged area"}, {"FOGSIG", "Fog signal"}, {"LIGHTS", "Light"},
    {"LITFLT", "Light float"}, {"LITVES", "Light vessel"}, {"LNDARE", "Land area"},
    {"OBSTRN", "Obstruction"}, {"RESARE", "Restricted area"}, {"RTPBCN", "Radar transponder beacon"},
    {"SOUNDG", "Sounding"}, {"TOPMAR", "Topmark"}, {"UWTROC", "Underwater rock"}, {"WRECKS", "Wreck"},
};

std::string describe_codes(std::string_view value, std::span<const char* const> meanings) {
    if (const auto colon = value.find(':'); value.starts_with('(') && value.ends_with(')') &&
        colon != value.npos) {
        value = value.substr(colon + 1, value.size() - colon - 2);
    }
    std::string descriptions;
    while (!value.empty()) {
        const auto comma = value.find(',');
        auto token = value.substr(0, comma);
        const auto first = token.find_first_not_of(' ');
        if (first != token.npos) {
            token = token.substr(first, token.find_last_not_of(' ') - first + 1);
            unsigned index{};
            const auto end = token.data() + token.size();
            const auto result = std::from_chars(token.data(), end, index);
            if (result.ec == std::errc{} && result.ptr == end && index < meanings.size() &&
                *meanings[index] != '\0') {
                if (!descriptions.empty()) {
                    descriptions += ", ";
                }
                descriptions += meanings[index];
            }
        }
        if (comma == value.npos) {
            break;
        }
        value.remove_prefix(comma + 1);
    }
    return descriptions;
}

std::string clean_text(std::string_view text) {
    std::string result(text);
    for (auto& ch : result) {
        if (const auto byte = static_cast<unsigned char>(ch); byte < 0x20U || byte == 0x7FU) {
            ch = ' ';
        }
    }
    return result;
}

} // namespace

std::string feature_attribute(std::string_view code, std::string_view value) {
    std::string result;
    const auto field = std::ranges::find(labels, code, &FieldLabel::code);
    if (field != std::end(labels)) {
        result = field->label;
        result += " (";
        result += code;
        result += ')';
    } else {
        result = code;
    }
    result += ": ";
    result += clean_text(value);
    if (field != std::end(labels)) {
        result += field->unit;
    }
    if (const auto meanings = code == "CATFOG" ? describe_codes(value, fog) :
                             code == "SIGGEN" ? describe_codes(value, generation) :
                             code == "LITCHR" ? describe_codes(value, light) :
                             code == "COLOUR" ? describe_codes(value, colours) : std::string{};
        !meanings.empty()) {
        result += " (";
        result += meanings;
        result += ')';
    }
    return result;
}

std::string feature_title(const FeatureInfo& feature) {
    const auto name = std::ranges::find(names, feature.acronym, [](const auto& row) { return row.first; });
    std::string title = name == std::end(names)
        ? feature.acronym : std::string(name->second) + " (" + feature.acronym + ')';
    if (!feature.name.empty()) {
        title += " - ";
        title += clean_text(feature.name);
    }
    return title;
}

void write_feature_info(std::ostream& out, std::span<const FeatureInfo> features, std::string_view acronym) {
    for (const auto& feature : features) {
        if (feature.acronym == acronym) {
            out << feature_title(feature) << " - " << feature.source_cell << '\n'
                << feature.attributes << '\n';
        }
    }
}

} // namespace chart
