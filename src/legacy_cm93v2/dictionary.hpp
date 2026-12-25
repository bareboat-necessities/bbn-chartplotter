/*
  Copyright (c) 2026 Mikhail Grushinskiy

  Based on the CM93 support of OpenCPN, Copyright (C) 2010 by David S. Register
  and the OpenCPN developers, GPL-2.0-or-later. See NOTICE.md.
*/

#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <string_view>

namespace chart::cm93 {

// The class of the areas in which a cell has data.
inline constexpr std::string_view coverageClass = "_m_sor";

// How a cell stores the value of an attribute. The codes are the ones that
// OpenCPN uses. An unlisted attribute has no value that can be skipped.
enum class ValueType : char {
    unknown = '?',
    word = 'I',
    byte = 'B',
    text = 'S',
    real = 'R',
    tenths = 'W',
    integer = 'G',
    prefixedText = 'C',
    list = 'L',
};

struct AttributeDefinition {
    std::string name;
    ValueType type{ValueType::unknown};
};

// Cells number their object classes and attributes. The names, mostly S-57
// acronyms, come from text files that are delivered with a set of cells.
struct Dictionary {
    std::array<std::string, 256> classes;
    std::array<AttributeDefinition, 256> attributes;

    // CM93OBJ.DIC, "NAME|number|...".
    void readClasses(std::string_view text);
    // ATTRLUT.DIC "NAME|number|...|...|...|type" or CM93ATTR.DIC "NAME|number|type".
    void readAttributes(std::string_view text);

    [[nodiscard]] bool complete() const;
};

} // namespace chart::cm93
