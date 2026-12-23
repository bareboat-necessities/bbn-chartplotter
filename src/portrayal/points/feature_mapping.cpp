/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "portrayal/points/detail.hpp"

namespace chart {

namespace point_detail {

std::string_view get(const EncPoint& point, std::string_view acronym) {
    const auto field = std::ranges::find(point.attributes, acronym,
                                         &std::pair<std::string, std::string>::first);
    return field == point.attributes.end() ? std::string_view{} : std::string_view(field->second);
}

std::string_view trimmed(std::string_view value) {
    const auto first = value.find_first_not_of(" \r\n\t");
    if (first == std::string_view::npos) {
        return {};
    }
    return value.substr(first, value.find_last_not_of(" \r\n\t") - first + 1U);
}

std::string_view unwrapped_list(std::string_view input) {
    // GDAL formats list fields as "(length:a,b,c)" unless LIST_AS_STRING is enabled.
    if (input.starts_with('(') && input.ends_with(')')) {
        const auto colon = input.find(':');
        if (colon == std::string_view::npos) {
            return {};
        }
        input = input.substr(colon + 1, input.size() - colon - 2);
    }
    return input.size() <= 1024 ? input : std::string_view{};
}

std::vector<int> integer_list(std::string_view input) {
    input = unwrapped_list(input);
    std::vector<int> values;
    while (!input.empty()) {
        const auto delimiter = input.find(',');
        if (const auto parsed = number<int>(input.substr(0, delimiter))) {
            values.push_back(*parsed);
        }
        if (delimiter == std::string_view::npos) {
            break;
        }
        input.remove_prefix(delimiter + 1);
    }
    return values;
}

std::vector<std::vector<int>> seabed_layers(std::string_view input) {
    input = unwrapped_list(input);
    if (input.empty()) return {};
    std::vector<std::vector<int>> layers(1);
    while (true) {
        const auto delimiter = input.find_first_of(",/");
        layers.back().push_back(number<int>(input.substr(0, delimiter)).value_or(0));
        if (delimiter == input.npos) break;
        if (input[delimiter] == '/') layers.emplace_back();
        input.remove_prefix(delimiter + 1);
    }
    return layers;
}

bool information_is(const EncPoint& point, std::string_view term) {
    const auto text = trimmed(get(point, "INFORM"));
    return text.size() == term.size() && g_ascii_strncasecmp(text.data(), term.data(), term.size()) == 0;
}

std::optional<int> virtual_aid_type(const EncPoint& point) {
    const auto class_name = trimmed(get(point, "CLSNAM"));
    const auto comma = class_name.find(',');
    const auto kind = trimmed(class_name.substr(0, comma));
    const auto equal = [](std::string_view lhs, std::string_view rhs) {
        return lhs.size() == rhs.size() && g_ascii_strncasecmp(lhs.data(), rhs.data(), rhs.size()) == 0;
    };
    if (!equal(kind, "Virtual AtoN") && !equal(kind, "Virtual AIS AtoN")) return std::nullopt;
    if (comma == class_name.npos) return 0;
    const auto category = trimmed(class_name.substr(comma + 1));
    // S-57 UOC Table 12.6 CLSNAM categories and S-101 DCEG §27.198 enumerations.
    constexpr std::array<std::pair<std::string_view, int>, 8> types{{
        {"North Cardinal", 1}, {"East Cardinal", 2}, {"South Cardinal", 3}, {"West Cardinal", 4},
        {"Isolated Danger", 9}, {"Safe Water", 10}, {"Special Purpose", 11}, {"Wreck Marking", 12},
    }};
    for (const auto& [name, value] : types) {
        if (equal(category, name)) return value;
    }
    const auto system = number<int>(get(point, "PORTRAYAL_BUOYAGE_SYSTEM"));
    if (system == 1 || system == 2) {
        const auto offset = system == 1 ? 0 : 2;
        if (equal(category, "Port Lateral")) return 5 + offset;
        if (equal(category, "Starboard Lateral")) return 6 + offset;
    }
    return 0;
}

bool morse_group(std::string_view group) {
    const auto letter = [](char c) { return c >= 'A' && c <= 'Z'; };
    return (!group.empty() && group.size() <= 4 && std::ranges::all_of(group, letter)) ||
           (group.size() == 2 && letter(group[0]) && group[1] >= '0' && group[1] <= '9');
}

std::string paper_fog_caption(const EncPoint& point) {
    constexpr std::array<std::string_view, 11> types{
        "", "GUN", "DIA", "SIREN", "HORN", "HORN", "HORN", "BELL", "WHIS", "GONG", "HORN",
    };
    const auto category = number<unsigned>(get(point, "CATFOG")).value_or(0);
    if (category == 0 || category >= types.size()) return {};
    std::string caption(types[category]);
    auto groups = trimmed(get(point, "SIGGRP"));
    while (!groups.empty()) {
        const bool bracketed = groups.starts_with('(');
        const auto end = bracketed ? groups.find(')') : groups.size();
        if (end == groups.npos) break;
        const auto group = bracketed ? groups.substr(1, end - 1) : groups;
        const auto digit = [](char c) { return c >= '0' && c <= '9'; };
        const bool count = !group.empty() && digit(group.front()) && digit(group.back()) &&
            group.find("++") == group.npos && std::ranges::all_of(group, [&](char c) { return digit(c) || c == '+'; });
        if (morse_group(group)) caption += " Mo(" + std::string(group) + ')';
        else if (count) caption += '(' + std::string(group) + ')';
        if (!bracketed) break;
        groups.remove_prefix(end + 1);
    }
    const auto append = [&](std::string_view key, const char* unit) {
        if (const auto value = number<double>(get(point, key)); value && *value > 0) {
            char buffer[32];
            if (const auto [end, error] = std::to_chars(buffer, buffer + sizeof(buffer), *value);
                error == std::errc{}) {
                caption += ' ';
                caption.append(buffer, end);
                caption += unit;
            }
        }
    };
    append("SIGPER", "s");
    append("VALMXR", "M");
    const auto generation = integer_list(get(point, "SIGGEN"));
    if (std::ranges::any_of(generation, [](auto code) { return code == 3 || code == 5 || code == 6; })) {
        caption += " (man)";
    }
    return caption;
}

std::string paper_racon_caption(const EncPoint& point) {
    const auto category = number<int>(get(point, "CATRTB"));
    if (category != 2 && category != 3) return {};
    auto group = trimmed(get(point, "SIGGRP"));
    if (group.size() >= 2 && group.starts_with('(') && group.ends_with(')')) {
        group = group.substr(1, group.size() - 2);
    }
    // IHO S-4 B-486.3 includes the identification with the paper legend.
    return morse_group(group) ? "RACON (" + std::string(group) + ')' : "RACON";
}

int vertical_technique(int s57_value) {
    // S-65 Annex B, technique of sounding measurement.
    switch (s57_value) {
        case 6: return 18; // mechanically swept
        case 7: return 15; // LIDAR
        case 14: return 17; // hyperspectral imagery
        default: return s57_value;
    }
}

bool bridge_opens(const EncPoint& feature) {
    const auto categories = integer_list(get(feature, "CATBRG"));
    return std::ranges::any_of(categories, [](int category) {
        return category == 2 || category == 3 || category == 4 || category == 5 || category == 7;
    });
}

const char* feature_code(const EncPoint& point, int primitive) {
    if (!point.s101_type.empty()) return point.s101_type.c_str();
    const auto mode = [&point](std::string_view key) { return number<int>(get(point, key)).value_or(0); };
    const auto source_primitive = primitive == 0 ? number<int>(get(point, "PRIM")).value_or(1) : primitive;
    if (point.acronym == "BOYSPP") {
        // S-65 Annex B §12.4.1.1 identifies the blue-and-yellow, vertically striped wreck mark.
        const auto shape = mode("BOYSHP");
        const auto categories = integer_list(get(point, "CATSPM"));
        const auto colors = integer_list(get(point, "COLOUR"));
        const auto pattern = integer_list(get(point, "COLPAT"));
        const bool wreck_colors = colors.size() == 2 &&
            std::ranges::find(colors, 5) != colors.end() && std::ranges::find(colors, 6) != colors.end();
        if (shape >= 1 && shape <= 6 && wreck_colors &&
            std::ranges::equal(categories, std::array{27}) && std::ranges::equal(pattern, std::array{2})) {
            return "EmergencyWreckMarkingBuoy";
        }
    }
    if (point.acronym == "SMCFAC" && source_primitive == 1) {
        const auto categories = integer_list(get(point, "CATSCF"));
        if (std::ranges::find(categories, 29) != categories.end()) {
            return "MooringBuoy";
        }
    }
    if (point.acronym == "MORFAC") {
        switch (mode("CATMOR")) {
            case 1:
            case 2: return "Dolphin";
            case 3: return "Bollard";
            case 4: return "ShorelineConstruction";
            case 5: return "Pile";
            case 7: return "MooringBuoy";
            default: return nullptr;
        }
    }
    if (point.acronym == "LIGHTS") {
        const auto categories = integer_list(get(point, "CATLIT"));
        if (std::ranges::find(categories, 6) != categories.end()) {
            return "LightAirObstruction";
        }
        if (std::ranges::find(categories, 7) != categories.end()) {
            return "LightFogDetector";
        }
        if ((!get(point, "SECTR1").empty() && !get(point, "SECTR2").empty()) ||
            std::ranges::find(categories, 1) != categories.end() ||
            std::ranges::find(categories, 16) != categories.end()) {
            return "LightSectored";
        }
        return "LightAllAround";
    }
    if (point.acronym == "LNDMRK") {
        const auto categories = integer_list(get(point, "CATLMK"));
        return std::ranges::find(categories, 19) != categories.end() ? "WindTurbine" : "Landmark";
    }
    if (point.acronym == "OBSTRN") {
        // S-65 Annex B §6.2.2 uses these explicit conventions for legacy obstructions.
        if (mode("CATOBS") == 7 && (source_primitive == 1 || source_primitive == 3)) {
            return "FoulGround";
        }
        if ((source_primitive == 2 || source_primitive == 3) && information_is(point, "Submerged weir")) {
            return "Dam";
        }
    }
    if (point.acronym == "CTNARE" && (source_primitive == 1 || source_primitive == 3) &&
        information_is(point, "Discoloured water")) {
        // S-65 Annex B §6.5 reserves the discoloured-water rule for this encoded information.
        return "DiscolouredWater";
    }
    if (point.acronym == "WEDKLP" && mode("CATWED") == 3) {
        return "Seagrass";
    }
    if (point.acronym == "CTRPNT") {
        return (mode("CATCTR") == 1 || mode("CATCTR") == 5) ? "Landmark" : nullptr;
    }
    if (point.acronym == "BRIDGE" || point.acronym == "DAMCON") {
        return "Landmark";
    }
    if (point.acronym == "RUNWAY") {
        return mode("CATRUN") == 2 ? "Helipad" : nullptr;
    }
    if (point.acronym == "TOPMAR") {
        return "Daymark";
    }
    if (point.acronym == "RESARE") {
        const auto categories = integer_list(get(point, "CATREA"));
        // S-65 Annex B assigns dredging areas to offshore production instead.
        return std::ranges::find(categories, 21) == categories.end() ? "RestrictedArea" : nullptr;
    }
    const auto match = std::ranges::find(feature_codes, point.acronym,
                                         &std::pair<std::string_view, const char*>::first);
    return match == std::ranges::end(feature_codes) ? nullptr : match->second;
}

} // namespace point_detail

std::optional<float> classifyHazardRank(const EncPoint& point) {
    return point_detail::hazardRank(point);
}

VisibilityMetadata classifyPointVisibility(const EncPoint& point, float compilationScale, unsigned usageBand,
                                           bool inland) {
    return pointVisibility(point, compilationScale, usageBand, inland);
}

const char* s57FeatureType(const EncPoint& feature, int primitive) {
    if (feature.acronym == "M_COVR" || feature.acronym == "M_CSCL") return "DataCoverage";
    if (feature.acronym == "SOUNDG") return "Sounding";
    if (feature.acronym == "M_NSYS") return "NavigationalSystemOfMarks";
    if (primitive >= 2 && !(feature.acronym == "RECTRC" && primitive == 3)) {
        const auto mapping = std::ranges::find(geometry_codes, feature.acronym,
                                              &std::pair<std::string_view, const char*>::first);
        if (mapping != std::ranges::end(geometry_codes)) return mapping->second;
    }
    return feature_code(feature, primitive);
}

const Attribute* s57Attribute(std::string_view source) {
    const auto mapping = std::ranges::find(attributes, source, &Attribute::source);
    return mapping == std::ranges::end(attributes) ? nullptr : &*mapping;
}

const Attribute* s101Attribute(std::string_view target) {
    const auto mapping = std::ranges::find_if(attributes, [target](const auto& attribute) {
        return target == attribute.target;
    });
    return mapping == std::ranges::end(attributes) ? nullptr : &*mapping;
}

std::string_view s101FeatureAcronym(std::string_view type) {
    static constexpr std::pair<std::string_view, std::string_view> native_types[]{
        {"Sounding", "SOUNDG"}, {"DataCoverage", "M_COVR"}, {"NavigationalSystemOfMarks", "M_NSYS"},
        {"LightAllAround", "LIGHTS"}, {"LightSectored", "LIGHTS"}, {"LightAirObstruction", "LIGHTS"},
        {"LightFogDetector", "LIGHTS"}, {"EmergencyWreckMarkingBuoy", "BOYSPP"}, {"MooringBuoy", "MORFAC"},
        {"Landmark", "LNDMRK"}, {"WindTurbine", "LNDMRK"}, {"FoulGround", "OBSTRN"},
        {"RestrictedArea", "RESARE"}, {"RestrictedAreaNavigational", "RESARE"}, {"Seagrass", "WEDKLP"},
        {"SpanFixed", "BRIDGE"}, {"SpanOpening", "BRIDGE"}, {"Dolphin", "MORFAC"}, {"Bollard", "MORFAC"},
        {"Helipad", "RUNWAY"},
    };
    // Build the reverse mapping once. All views refer to static vocabulary
    // entries. Native aliases take precedence, then the first matching code.
    static const auto acronyms = [] {
        std::unordered_map<std::string_view, std::string_view> result;
        result.reserve(std::size(native_types) + std::size(feature_codes) + std::size(geometry_codes));
        for (const auto& [name, code] : native_types) result.try_emplace(name, code);
        for (const auto& [code, name] : feature_codes) result.try_emplace(name, code);
        for (const auto& [code, name] : geometry_codes) result.try_emplace(name, code);
        return result;
    }();
    const auto found = acronyms.find(type);
    return found == acronyms.end() ? type : found->second;
}

int s101VerticalTechnique(int s57_value) {
    return vertical_technique(s57_value);
}

} // namespace chart
