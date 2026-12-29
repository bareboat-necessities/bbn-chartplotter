/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "enc/enc_text.hpp"
#include "enc/enc_codes.hpp"
#include "enc/enc_signals.hpp"
#include "enc/s57_crosswalk.hpp"

#include <cpl_string.h>
#include <ogr_feature.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <utility>

namespace chart {
namespace {

std::string textField(const OGRFeature& feature, const char* name) {
    const int index = feature.GetFieldIndex(name);
    if (index < 0 || !feature.IsFieldSetAndNotNull(index)) {
        return {};
    }
    const char* value = feature.GetFieldAsString(index);
    if (!value || !CPLIsUTF8(value, -1)) {
        return {};
    }

    std::string text(value);
    for (char& character : text) {
        if (static_cast<unsigned char>(character) < ' ') {
            character = ' ';
        }
    }
    const auto start = text.find_first_not_of(' ');
    const auto end = text.find_last_not_of(' ');
    if (start == std::string::npos) {
        return {};
    }
    text = text.substr(start, end - start + 1);
    constexpr std::size_t maxBytes = 120;
    if (text.size() > maxBytes) {
        std::size_t length = maxBytes;
        while ((static_cast<unsigned char>(text[length]) & 0xC0U) == 0x80U) {
            --length;
        }
        text.resize(length);
    }
    return text;
}

std::optional<double> numberField(const OGRFeature& feature, const char* name) {
    const int index = feature.GetFieldIndex(name);
    if (index < 0 || !feature.IsFieldSetAndNotNull(index)) {
        return std::nullopt;
    }
    const auto value = feature.GetFieldAsDouble(index);
    return std::isfinite(value) ? std::optional{value} : std::nullopt;
}

std::string decimal(double value) {
    std::array<char, 32> storage{};
    const auto [end, error] = std::to_chars(storage.data(), storage.data() + storage.size(),
                                            value, std::chars_format::fixed, 1);
    if (error != std::errc{}) {
        return {};
    }
    std::string text(storage.data(), end);
    if (text.ends_with(".0")) {
        text.resize(text.size() - 2);
    }
    return text;
}

template<std::size_t Size>
std::string abbreviations(const OGRFeature& feature, const char* field,
                          const std::array<std::string_view, Size>& names, std::string_view join) {
    std::string result;
    enc_codes::fieldCodes(feature, field, [&](int code) {
        if (code < 0 || static_cast<std::size_t>(code) >= Size || names[code].empty()) return;
        if (!result.empty()) result += join;
        result += names[code];
    });
    return result;
}

} // namespace

bool reliefGeographicClass(std::string_view layer) {
    constexpr std::array classes{"LNDARE", "LNDRGN", "BUAARE", "SEAARE", "RIVERS", "LAKARE",
                                 "CANALS", "DOCARE", "HRBARE", "FAIRWY"};
    return std::ranges::find(classes, layer) != classes.end();
}

std::optional<EncLabel> encLabel(std::string_view layer, const OGRFeature& feature) {
    if (layer == "LIGHTS") {
        auto text = encLightCode(feature);
        if (!text.empty()) {
            return EncLabel{std::move(text), -2, 2.0, true, EncLabelKind::light};
        }
    } else if (layer == "FOGSIG") {
        auto text = encFogSignalCode(feature);
        if (!text.empty()) {
            return EncLabel{std::move(text), -1, 2.0, true, EncLabelKind::fogSignal};
        }
    }
    if (layer == "SBDARE") {
        constexpr std::array<std::string_view, 19> surfaces{
            "", "M", "Cy", "Si", "S", "St", "G", "P", "Cb", "R", "", "L", "", "", "Co", "", "", "Sh", "Bo"
        };
        auto text = abbreviations(feature, "NATSUR", surfaces, ".");
        if (!text.empty()) {
            return EncLabel{std::move(text), 4, 1.3, false};
        }
    }

    if (layer == "CURENT" || layer == "TS_FEB") {
        const auto speed = numberField(feature, "CURVEL");
        if (speed && *speed > 0) return EncLabel{decimal(*speed) + " kn", 3, 1.45, true};
        return std::nullopt;
    }

    if (layer == "NEWOBJ" && textField(feature, "CLSNAM") == chartTextClass) {
        auto text = textField(feature, "OBJNAM");
        if (!text.empty()) return EncLabel{std::move(text), 2, 2.25, false}; // Like the name of a region.
    }

    constexpr std::array areas{"SEAARE", "FAIRWY", "ACHARE", "LNDRGN", "LNDARE", "DOCARE", "RESARE",
                               "HRBARE", "RIVERS", "CANALS", "LAKARE", "SPLARE", "TSSRON", "DWRTPT"};
    constexpr std::array marks{"BERTHS", "MORFAC", "BCNSPP", "LNDMRK", "OFSPLF", "RTPBCN", "FOGSIG",
                               "BRIDGE", "LIGHTS", "DEPARE", "DRGARE", "WRECKS", "OBSTRN"};
    const bool aid = layer.starts_with("BOY") || layer.starts_with("BCN");
    const bool area = std::ranges::find(areas, layer) != areas.end();
    const bool overhead = layer == "BRIDGE" || layer == "CBLOHD" || layer == "PIPOHD" || layer == "CONVYR" || layer == "GATCON";
    if (!area && !aid && !overhead && std::ranges::find(marks, layer) == marks.end()) {
        return std::nullopt;
    }

    auto name = textField(feature, "NOBJNM");
    if (name.empty()) {
        name = textField(feature, "OBJNAM");
    }
    if (overhead) {
        // The clearance that is safe from an electric arc comes before the measured one.
        auto clearance = numberField(feature, "VERCSA");
        const bool safe = clearance.has_value();
        for (const auto* field : {"VERCLR", "VERCCL"}) {
            if (!clearance) clearance = numberField(feature, field);
        }
        if (clearance && *clearance > 0 && *clearance < 1000) {
            if (!name.empty()) {
                name += '\n';
            }
            name += (safe ? "Sf clr " : "Clr ") + decimal(*clearance) + " m";
        }
    }
    if (name.empty()) {
        return std::nullopt;
    }
    const int priority = overhead || layer == "FAIRWY" || layer == "ACHARE" ? 0 :
                         area ? 2 : layer == "BERTHS" ? 3 : 1;
    return EncLabel{std::move(name), priority, area ? 2.25 : 1.45, !area};
}

} // namespace chart
