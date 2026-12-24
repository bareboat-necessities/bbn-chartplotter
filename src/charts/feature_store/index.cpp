/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "charts/feature_store/index.hpp"
#include "enc/s101_text.hpp"
#include <cmath>
#include <type_traits>

namespace chart::feature_store_detail {

void quoted(std::string& result, std::string_view text) {
    constexpr std::string_view hex = "0123456789abcdef";
    result += '"';
    for (unsigned char character : text) {
        if (character == '"' || character == '\\') {
            result += '\\';
        } else if (character < 0x20) {
            result += "\\u00";
            result += hex[character >> 4];
            result += hex[character & 0xf];
            continue;
        }
        result += static_cast<char>(character);
    }
    result += '"';
}

template<class T>
void jsonValue(std::string& result, const T& value) {
    if constexpr (std::is_same_v<T, std::string>) {
        quoted(result, value);
    } else if constexpr (std::is_same_v<T, std::monostate>) {
        result += "null";
    } else if constexpr (std::is_same_v<T, bool>) {
        result += value ? "true" : "false";
    } else if constexpr (std::is_arithmetic_v<T>) {
        char text[64];
        const auto converted = std::to_chars(std::begin(text), std::end(text), value);
        if (std::isfinite(value) && converted.ec == std::errc{}) result.append(text, converted.ptr);
        else result += "null";
    } else {
        result += '[';
        bool comma = false;
        for (const auto& item : value) {
            if (comma) result += ',';
            jsonValue(result, item);
            comma = true;
        }
        result += ']';
    }
}

void appendAttributesJson(std::string& result, const std::vector<FeatureAttribute>& attributes) {
    result += '{';
    const auto first = result.size();
    for (const auto& attribute : attributes) {
        if (result.size() > first) result += ',';
        quoted(result, attribute.code);
        result += ':';
        std::visit([&](const auto& value) {
            if constexpr (!std::is_same_v<std::decay_t<decltype(value)>, std::shared_ptr<const SharedField>>) {
                jsonValue(result, value);
            }
        }, attribute.value());
    }
    result += '}';
}

std::string attributesJson(const std::vector<FeatureAttribute>& attributes) {
    std::string result;
    appendAttributesJson(result, attributes);
    return result;
}

std::string_view nameOf(const ChartFeature& feature) {
    for (const auto* attributes : {&feature.attributes, &feature.sourceAttributes}) {
        for (const auto& attribute : *attributes) {
            if (attribute.code != "OBJNAM" && attribute.code != "NOBJNM" &&
                attribute.code != "featureName" && attribute.code != "name" &&
                attribute.code != "featureName.name" && attribute.code != "featureName/name" &&
                !attribute.code.starts_with("featureName.name[")) continue;
            if (const auto* name = std::get_if<std::string>(&attribute.value()); name && !name->empty()) return *name;
            if (const auto* names = std::get_if<std::vector<std::string>>(&attribute.value());
                names && !names->empty()) return names->front();
        }
    }
    // S-101 repeats a name by language.
    return preferredText(languageTexts(feature.attributes, "featureName", "name"), "eng");
}

bool validExtent(const FeatureQueryExtent& extent) {
    return extent.west >= -180 && extent.west <= 180 && extent.east >= -180 && extent.east <= 180 &&
           extent.south >= -90 && extent.north <= 90 && extent.south <= extent.north;
}

void indexText(const ChartFeature& record, std::string& text) {
    text.clear();
    appendAttributesJson(text, record.attributes);
    text += ' ';
    appendAttributesJson(text, record.sourceAttributes);
}

// Accumulate exactly the inputs needed to reconstruct the original FTS columns.
// Geometry and links do not participate. The dataset dictionary is hashed once.
void hashSearchRow(Xxh64& hash, sqlite3_int64 id, std::string_view type, std::string_view source,
                   std::string_view name, View payload, sqlite3_int64 workspace) {
    hash.add(&id, sizeof(id));
    hash.add(&workspace, sizeof(workspace));
    hashPart(hash, type);
    hashPart(hash, source);
    hashPart(hash, name);
    hashPart(hash, payload);
}

std::optional<std::uint64_t> generationOrder(sqlite3* db, std::string_view source, std::string_view member,
                                             std::string_view fingerprint, bool managedOnly) {
    const auto query = std::string(R"sql(
        SELECT d.record_order FROM dataset d
        WHERE d.source = ?1 AND d.member = ?2 AND d.fingerprint = ?3
    )sql") + (managedOnly ? " AND d.managed <> 0" : "");
    const Statement existing(db, query);
    existing.bind(1, source);
    existing.bind(2, member);
    existing.bind(3, fingerprint);
    if (!existing.row()) return std::nullopt;
    return std::bit_cast<std::uint64_t>(existing.integer(0));
}

} // namespace chart::feature_store_detail
