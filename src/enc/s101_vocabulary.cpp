/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "enc/s101_vocabulary.hpp"

#include <algorithm>
#include <iterator>
#include <utility>

namespace chart {
namespace {

struct ListedValue {
    std::string_view attribute;
    std::int64_t code;
    std::string_view label;
};

#include "enc/s101_vocabulary.inc"

static_assert(std::ranges::is_sorted(catalogueAttributes, {}, &CatalogueAttribute::name));

} // namespace

const CatalogueAttribute* catalogueAttribute(std::string_view name) {
    const auto found = std::ranges::lower_bound(catalogueAttributes, name, {}, &CatalogueAttribute::name);
    return found != std::end(catalogueAttributes) && found->name == name ? &*found : nullptr;
}

std::string_view listedValue(std::string_view attribute, std::int64_t code) {
    const auto key = [](const ListedValue& value) { return std::pair(value.attribute, value.code); };
    const auto found = std::ranges::lower_bound(listedValues, std::pair(attribute, code), {}, key);
    return found != std::end(listedValues) && key(*found) == std::pair(attribute, code) ? found->label : std::string_view{};
}

bool attributeRepeats(const CatalogueAttribute& attribute, std::string_view container) {
    return attribute.repeats != std::ranges::binary_search(multiplicityExceptions, std::pair(attribute.name, container));
}

} // namespace chart
