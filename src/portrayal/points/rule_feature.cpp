/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "portrayal/points/rule_feature.hpp"

#include "portrayal/points/detail.hpp"

namespace chart::point_detail {
namespace {

std::string joined(const std::vector<int>& values) {
    std::string text;
    for (const auto value : values) text += (text.empty() ? "" : ",") + std::to_string(value);
    return text;
}

std::string s100_date(std::string_view input) {
    if (input.size() == 8 && std::ranges::all_of(input, [](char character) {
            return character >= '0' && character <= '9';
        })) {
        return std::string(input.substr(0, 4)) + '-' + std::string(input.substr(4, 2)) + '-' +
               std::string(input.substr(6, 2));
    }
    return {};
}

std::optional<double> bearing(std::string_view text) {
    const auto value = number<double>(text);
    return value && *value >= 0.0 && *value <= 360.0 ? value : std::nullopt;
}

} // namespace

void RuleFeature::real(std::string_view path, std::optional<double> value) {
    if (!value) return;
    char buffer[32];
    const auto [end, error] = std::to_chars(buffer, buffer + sizeof(buffer), *value);
    if (error == std::errc{}) add(path, own({buffer, end}), AttributeType::real);
}

void RuleFeature::read(const EncPoint& point, const char* type, int primitive, std::optional<int> topmark,
                       std::span<const EncPoint* const> members) {
    type_ = type;
    primitive_ = primitive;
    attributes_.clear();
    owned_.clear();
    native_ = native_mark(point);
    if (native_) {
        for (const auto& [path, value] : point.attributes) add(path, value);
        // The span rules expect these mandatory attributes, also when a producer left them out.
        const std::string_view rule(type);
        if (rule == "SpanFixed") complex("verticalClearanceFixed");
        if (rule == "SpanOpening") {
            complex("verticalClearanceClosed");
            complex("verticalClearanceOpen");
        }
        return;
    }
    convert(point, topmark, members);
}

void RuleFeature::crosswalk(const EncPoint& point) {
    for (const auto& [name, value] : point.attributes) {
        // OSEA keeps the attributes that the community layer has always drawn.
        const auto* attribute = point.native_s101
            ? s101Attribute(name) : s57Attribute(name);
        if (!attribute) continue;
        switch (attribute->kind) {
            case ValueKind::integer: add(attribute->target, value, AttributeType::integer); break;
            case ValueKind::scaled: add(attribute->target, value, AttributeType::real); break;
            case ValueKind::text_list:
                if (!value.empty()) add(attribute->target, value, AttributeType::text, true);
                break;
            case ValueKind::list:
                if (attribute->source == "TECSOU") {
                    auto values = integer_list(value);
                    std::ranges::transform(values, values.begin(), vertical_technique);
                    integers(attribute->target, own(joined(values)));
                } else {
                    integers(attribute->target, value);
                }
                break;
            case ValueKind::radar_conspicuous:
                // S-65 §12.12 also treats a conspicuous radar reflector as true.
                if (const auto code = number<int>(value); code && *code >= 1 && *code <= 3) {
                    boolean(attribute->target, *code != 2);
                } else if (value == "true" || value == "false") {
                    boolean(attribute->target, value == "true");
                }
                break;
        }
    }
}

void RuleFeature::clearance(const EncPoint& point, std::string_view target, std::string_view value) {
    complex(target);
    const auto part = [&](std::string_view name) { return own(std::string(target) + '.' + std::string(name)); };
    real(part("verticalClearanceValue"), number<double>(value));
    real(part("verticalUncertainty.uncertaintyFixed"), number<double>(get(point, "VERACC")));
}

void RuleFeature::seabed(const EncPoint& point) {
    constexpr std::array<std::string_view, 19> natures{
        "", "M", "Cy", "Si", "S", "St", "G", "P", "Cb", "R", "", "R", "", "", "Co", "", "", "Sh", "R",
    };
    constexpr std::array<std::string_view, 11> qualifiers{
        "", "f", "m", "c", "bk", "sy", "so", "sf", "v", "ca", "h",
    };
    std::string materials(get(point, "NATSUR"));
    if (materials.empty() && point.native_s101) {
        // OSEA represents a mixture as repeated S-101 complex attributes.
        // Preserve the source order used by the catalogue's seabed legend.
        for (const auto& [path, value] : point.attributes) {
            if (path == "surfaceCharacteristics.natureOfSurface" ||
                (path.starts_with("surfaceCharacteristics[") && path.ends_with("].natureOfSurface"))) {
                materials += (materials.empty() ? "" : ",") + value;
            }
        }
    }
    const auto nature = seabed_layers(materials);
    const auto quality = seabed_layers(get(point, "NATQUA"));
    std::string label;
    int index = 0;
    const auto part = [&](std::string_view name) {
        return own("surfaceCharacteristics[" + std::to_string(index) + "]." + std::string(name));
    };
    for (std::size_t layer = 0; layer < nature.size(); ++layer) {
        std::string layer_label;
        for (std::size_t item = 0; item < nature[layer].size(); ++item) {
            const auto kind = static_cast<std::size_t>(nature[layer][item]);
            if (kind >= natures.size() || natures[kind].empty()) continue;
            const auto qualifier = layer < quality.size() && item < quality[layer].size()
                ? static_cast<std::size_t>(quality[layer][item]) : 0;
            ++index;
            integer(part("natureOfSurface"), static_cast<int>(kind));
            integer(part("underlyingLayer"), static_cast<int>(layer));
            if (!layer_label.empty()) layer_label += ' ';
            if (qualifier > 0 && qualifier < qualifiers.size()) {
                integer(part("natureOfSurfaceQualifyingTerms"), static_cast<int>(qualifier));
                layer_label += qualifiers[qualifier];
            }
            layer_label += natures[kind];
        }
        if (!layer_label.empty()) {
            if (!label.empty()) label += '/';
            label += layer_label;
        }
    }
    if (nature.empty() && quality.size() == 1 && std::ranges::equal(quality.front(), std::array{10})) {
        ++index;
        integer(part("natureOfSurfaceQualifyingTerms"), 10);
        integer(part("underlyingLayer"), 0);
        boolean("_hardBottom", true);
    }
    if (!label.empty()) text("_seabedLabel", own(std::move(label)));
}

void RuleFeature::light(const EncPoint& point) {
    const auto range = number<double>(get(point, "VALNMR"));
    boolean("majorLight", range && *range >= 10.0);
    complex("rhythmOfLight");
    add("rhythmOfLight.lightCharacteristic", get(point, "LITCHR"), AttributeType::integer);
    add("rhythmOfLight.signalPeriod", get(point, "SIGPER"), AttributeType::real);
    text("rhythmOfLight.signalGroup", own(signalGroups(point)));
}

void RuleFeature::sectors(const EncPoint& point, std::span<const EncPoint* const> members) {
    // S-101 describes the sectors of one light by their common rhythm.
    struct Rhythm {
        std::optional<int> characteristic;
        std::optional<long long> period; // Thousandths of a second, as the rules compare it.
        std::string group;
        std::string_view sequence;
        int sectors{};
        bool operator==(const Rhythm& other) const {
            return std::tie(characteristic, period, group, sequence) ==
                   std::tie(other.characteristic, other.period, other.group, other.sequence);
        }
    };
    std::vector<Rhythm> rhythms;
    const auto sector = [&](const EncPoint& source) {
        const auto period = number<double>(get(source, "SIGPER"));
        Rhythm rhythm{number<int>(get(source, "LITCHR")),
                      period ? std::optional(std::llround(*period * 1000.0)) : std::nullopt,
                      signalGroups(source), get(source, "SIGSEQ")};
        auto found = std::ranges::find(rhythms, rhythm);
        const bool added = found == rhythms.end();
        if (added) found = rhythms.insert(found, rhythm);
        const auto characteristic = "sectorCharacteristics[" + std::to_string(found - rhythms.begin() + 1) + "].";
        if (added) {
            add(own(characteristic + "lightCharacteristic"), get(source, "LITCHR"), AttributeType::integer);
            add(own(characteristic + "signalPeriod"), get(source, "SIGPER"), AttributeType::real);
            text(own(characteristic + "signalGroup"), own(std::move(rhythm.group)));
        }
        const auto prefix = characteristic + "lightSector[" + std::to_string(++found->sectors) + "].";
        const auto part = [&](std::string_view name) { return own(prefix + std::string(name)); };
        integers(part("colour"), get(source, "COLOUR"));
        integers(part("lightVisibility"), get(source, "LITVIS"));
        add(part("valueOfNominalRange"), get(source, "VALNMR"), AttributeType::real);
        const auto first = bearing(get(source, "SECTR1"));
        const auto last = bearing(get(source, "SECTR2"));
        const auto orientation = bearing(get(source, "ORIENT"));
        if (first && last) {
            real(part("sectorLimit.sectorLimitOne.sectorBearing"), first);
            real(part("sectorLimit.sectorLimitTwo.sectorBearing"), last);
        } else if (orientation) {
            boolean(part("directionalCharacter.moireEffect"), hasCategory(source, "CATLIT", {16}));
            real(part("directionalCharacter.orientation.orientationValue"), orientation);
        }
    };
    sector(point);
    for (const auto* member : members) sector(*member);
}

void RuleFeature::convert(const EncPoint& point, std::optional<int> topmark, std::span<const EncPoint* const> members) {
    const std::string_view rule(type_);
    const std::string_view acronym(point.acronym);
    crosswalk(point);
    if (rule == "VirtualAISAidToNavigation") {
        integer("virtualAISAidToNavigationType", virtual_aid_type(point).value_or(0));
    }
    if (const auto quality = get(point, "QUAPOS"); number<int>(quality)) {
        add("_spatialQuality.qualityOfHorizontalMeasurement", quality, AttributeType::integer);
    }
    if (acronym == "M_QUAL") {
        // S-65 Annex B §2.2.3.1 preserves CATZOC as the basis of transitional portrayal.
        complex("zoneOfConfidence");
        if (const auto category = number<int>(get(point, "CATZOC")); category && *category >= 1 && *category <= 6) {
            integer("zoneOfConfidence.categoryOfZoneOfConfidenceInData", *category);
        }
    }
    if (acronym == "NAVLNE") {
        add("categoryOfNavigationLine", get(point, "CATNAV"), AttributeType::integer);
        complex("orientation");
        real("orientation.orientationValue", bearing(get(point, "ORIENT")));
    }
    if (acronym == "DISMAR") {
        // Inland distance marks carry the chainage in wtwdis. A legacy S-57
        // dictionary may omit its unit, so display the source number alone.
        if (const auto distance = number<double>(get(point, "wtwdis")); distance && std::isfinite(*distance)) {
            std::array<char, 32> digits;
            std::snprintf(digits.data(), digits.size(), "%.14g", *distance);
            std::string label(digits.data());
            if (label.find_first_not_of("-0123456789") == label.npos) label += ".0";
            add("measuredDistanceValue.waterwayDistance", own(std::move(label)), AttributeType::text);
        }
    }
    text("_name", get(point, "OBJNAM"));
    text("featureName.name", get(point, "OBJNAM"));
    const auto information = get(point, "INFORM");
    text("information.text", information.empty() ? get(point, "NINFOM") : information);
    text("information.fileReference", get(point, "TXTDSC"));
    text("fixedDateRange.dateStart", own(s100_date(get(point, "DATSTA"))));
    text("fixedDateRange.dateEnd", own(s100_date(get(point, "DATEND"))));
    if (acronym == "WRECKS" && get(point, "VALSOU").empty() && get(point, "HEIGHT").empty() &&
        get(point, "WATLEV").empty()) {
        // Preserve the S-52 WRECKS05 clearance for a categorized wreck with
        // unknown water level and no surveyed sounding or height.
        const auto category = number<int>(get(point, "CATWRK"));
        if (category == 2) {
            real("defaultClearanceDepth", -15.0);
        } else if (category == 1) {
            const auto depth = number<double>(get(point, "SURROUNDING_DEPTH")).value_or(0.0);
            real("defaultClearanceDepth", std::max(20.1, depth - 66.0));
        }
    }
    if (acronym == "OBSTRN" && rule == "Obstruction") {
        // These standardized S-57 INFORM values convert to S-101 category values.
        // Volcanoes are valid only as point features.
        constexpr std::pair<std::string_view, int> categories[]{
            {"Active submarine volcano", 21}, {"Wave energy device", 12}, {"Underwater turbine", 20},
            {"Decommissioned platform jacket", 24},
        };
        for (const auto& [term, category] : categories) {
            if (!information_is(point, term) || (category == 21 && primitive_ != 1)) continue;
            integer("categoryOfObstruction", category);
        }
    }
    if (acronym == "OBSTRN" && rule == "Dam") integer("categoryOfDam", 1);
    if (acronym == "CTRPNT") {
        integers("categoryOfLandmark", number<int>(get(point, "CATCTR")) == 1 ? "22" : "23");
        integer("visualProminence", 2);
    }
    if (point.s101_type == "MooringArea") {
        integers("categoryOfMooringArea", get(point, "categoryOfMooringArea"));
    }
    if (acronym == "RESARE") {
        auto categories = integer_list(get(point, "CATREA"));
        std::ranges::replace(categories, 26, 32);
        integers("categoryOfRestrictedArea", own(joined(categories)));
    }
    if (acronym == "OSPARE") {
        // S-65 Annex B §11.7.4 maps wind and tank farms from CATPRA.
        // S-57 can identify wave and current farms in a standardized INFORM value.
        const auto source = number<int>(get(point, "CATPRA"));
        const auto category = source == 9 ? 1 : source == 8 ? 4 : information_is(point, "Wave farm") ? 2 :
                              information_is(point, "Current farm") ? 3 : 0;
        if (category) integer("categoryOfOffshoreProductionArea", category);
    }
    if (acronym == "RDOCAL") {
        // S-101 uses an orientation list that may be empty. An S-57 radio
        // calling-in feature carries at most one bearing.
        const auto direction = get(point, "ORIENT");
        add("orientationValue", bearing(direction) ? direction : ""sv, AttributeType::real, true);
    }
    if (acronym == "SMCFAC" && rule == "MooringBuoy") {
        // S-65 Annex B §4.6.5 supplies a spherical shape for a converted visitors' mooring.
        integer("buoyShape", 3);
        boolean("visitorsMooring", true);
    }
    if (acronym == "MORFAC") {
        const auto category = number<int>(mooringCategory(point)).value_or(0);
        if (category == 1 || category == 2) {
            integer("categoryOfDolphin", category);
        } else if (category == 4) {
            integer("categoryOfShorelineConstruction", 23);
        } else if (category == 7 && get(point, "BOYSHP").empty()) {
            integer("buoyShape", 3);
        }
    }
    if (const auto category = number<int>(get(point, "CATTRK"))) boolean("basedOnFixedMarks", *category == 1);
    if (primitive_ == 1 && (acronym == "BRIDGE" || acronym == "DAMCON")) {
        // S-65 §§4.8.5 and 4.8.10 convert point dams and bridges to landmarks.
        integers("categoryOfLandmark", acronym == "BRIDGE" ? "26" : "27");
        if (get(point, "CONVIS").empty()) integer("visualProminence", 2);
    } else if (acronym == "BRIDGE") {
        boolean("openingBridge", bridge_opens(point));
    }
    if (acronym == "TUNNEL" || acronym == "CONVYR" || rule == "SpanFixed" || rule == "SpanOpening") {
        if (const auto width = number<double>(get(point, "HORCLR"))) {
            real("horizontalClearanceFixed.horizontalClearanceValue", *width);
            real("horizontalClearanceFixed.horizontalDistanceUncertainty", number<double>(get(point, "HORACC")));
        }
        if (rule == "SpanOpening") {
            clearance(point, "verticalClearanceClosed", get(point, "VERCCL"));
            clearance(point, "verticalClearanceOpen", get(point, "VERCOP"));
            boolean("verticalClearanceOpen.verticalClearanceUnlimited", !has(point, "VERCOP"));
        } else if (rule == "SpanFixed" || number<double>(get(point, "VERCLR"))) {
            clearance(point, "verticalClearanceFixed", get(point, "VERCLR"));
        }
    } else if (acronym == "CBLOHD" || acronym == "PIPOHD") {
        if (number<double>(get(point, "VERCLR"))) clearance(point, "verticalClearanceFixed", get(point, "VERCLR"));
        if (acronym == "CBLOHD" && number<double>(get(point, "VERCSA"))) {
            clearance(point, "verticalClearanceSafe", get(point, "VERCSA"));
        }
    }
    if (topmark) integer("topmark.topmarkDaymarkShape", *topmark);
    if (acronym == "TS_FEB" || acronym == "CURENT") {
        complex("speed");
        add("speed.speedMaximum", get(point, "CURVEL"), AttributeType::real);
    }
    if (acronym == "MAGVAR") {
        // S-101 encodes the S-57 reference year as a year-only truncated date.
        const auto year = trimmed(get(point, "RYRMGV"));
        if (year.size() == 4 && number<int>(year).value_or(0) > 0) {
            text("referenceYearForMagneticVariation", own(std::string(year) + "----"));
        }
    }
    if (acronym == "LOCMAG") {
        // S-65 Annex B §3.1.2 converts VALLMA in decimal minutes to the
        // S-101 complex attribute in degrees. An absent value has no label.
        if (const auto value = number<double>(get(point, "VALLMA"))) {
            real("valueOfLocalMagneticAnomaly.magneticAnomalyValue", *value / 60.0);
        }
    }
    if (acronym == "SBDARE") seabed(point);
    if (acronym == "LIGHTS") {
        light(point);
        if (rule == "LightSectored") sectors(point, members);
    }
}

} // namespace chart::point_detail
