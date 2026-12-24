/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include <cstdint>
#include <string_view>

namespace chart {

// How a rule reads an attribute. Enumerations are integers. Dates may lack a year, month or day.
enum class AttributeType : std::uint8_t { integer, real, boolean, text, date, complex };

struct CatalogueAttribute {
    std::string_view name;
    AttributeType type;
    bool repeats; // In most of the types that bind it.
};

// The feature catalogue's definition, or null for an unknown name.
const CatalogueAttribute* catalogueAttribute(std::string_view name);

// The catalogue's English words for a listed value. Empty for an unknown one.
std::string_view listedValue(std::string_view attribute, std::int64_t code);

// Whether a feature, information type or complex attribute may repeat it.
bool attributeRepeats(const CatalogueAttribute& attribute, std::string_view container);

} // namespace chart
