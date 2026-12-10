/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "enc/feature_model.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <type_traits>

namespace chart {

const AttributeValue* featureAttribute(const std::vector<FeatureAttribute>& attributes, std::string_view code) {
    const auto item = std::ranges::find(attributes, code, &FeatureAttribute::code);
    return item == attributes.end() ? nullptr : &item->value;
}

std::string attributeText(const AttributeValue& value) {
    return std::visit([]<typename T>(const T& field) -> std::string {
        if constexpr (std::is_same_v<T, std::monostate>) {
            return {};
        } else if constexpr (std::is_same_v<T, std::string>) {
            return field;
        } else if constexpr (std::is_same_v<T, bool>) {
            return field ? "true" : "false";
        } else if constexpr (std::is_arithmetic_v<T>) {
            std::array<char, 64> buffer;
            const auto result = std::to_chars(buffer.data(), buffer.data() + buffer.size(), field);
            return result.ec == std::errc{} ? std::string(buffer.data(), result.ptr) : std::string{};
        } else {
            std::string result;
            for (const auto& item : field) {
                if (!result.empty()) result.push_back(',');
                result += attributeText(AttributeValue(item));
            }
            return result;
        }
    }, value);
}

bool isInlandEnc(const DatasetMetadata& metadata) {
    if (metadata.standard != EncStandard::s57) return false;
    const auto* product = featureAttribute(metadata.sourceAttributes, "DSID_PRSP");
    if (!product) return false;
    if (const auto* code = std::get_if<std::int64_t>(product)) return *code == 10;
    if (const auto* code = std::get_if<std::string>(product)) return *code == "10";
    return false;
}

std::string_view inlandEncProfileVersion(const DatasetMetadata& metadata) {
    if (!isInlandEnc(metadata)) return {};
    const auto* version = featureAttribute(metadata.sourceAttributes, "DSID_PRED");
    if (version) {
        if (const auto* text = std::get_if<std::string>(version)) return *text;
    }
    return {};
}

} // namespace chart
