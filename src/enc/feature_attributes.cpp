/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "enc/feature_model.hpp"
#include "enc/s57_vocabulary.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <type_traits>

namespace chart {

namespace {

const NameDictionary& crosswalkVocabulary() {
    static const NameDictionary fixed = [] {
        NameDictionary names;
        NameScope scope(names);
        const auto add = [](std::string_view source, std::string_view target) {
            (void)SharedName{source};
            (void)SharedName{target};
        };
        for (const auto& item : s57::attributes) add(item.source, item.target);
        for (const auto& item : s57::feature_codes) add(item.first, item.second);
        for (const auto& item : s57::geometry_codes) add(item.first, item.second);
        return names;
    }();
    return fixed;
}

} // namespace

FeatureVocabulary::FeatureVocabulary() : NameScope(&crosswalkVocabulary()) {}

bool FeatureAttribute::shareable() const {
    if (const auto* text = std::get_if<std::string>(&storage_)) return text->size() >= 64;
    if (const auto* list = std::get_if<std::vector<std::int64_t>>(&storage_)) return list->size() >= 8;
    if (const auto* list = std::get_if<std::vector<double>>(&storage_)) return list->size() >= 8;
    if (const auto* list = std::get_if<std::vector<std::string>>(&storage_)) {
        return list->size() >= 2 || (!list->empty() && list->front().size() >= 64);
    }
    return false;
}

const AttributeValue* featureAttribute(const std::vector<FeatureAttribute>& attributes, std::string_view code) {
    const auto item = std::ranges::find(attributes, code, [](const auto& field) { return std::string_view(field.code); });
    return item == attributes.end() ? nullptr : &item->value();
}

std::string attributeText(const AttributeValue& value) {
    return std::visit([]<typename T>(const T& field) -> std::string {
        if constexpr (std::is_same_v<T, std::shared_ptr<const SharedField>>) {
            return attributeText(field->value);
        } else if constexpr (std::is_same_v<T, std::monostate>) {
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
