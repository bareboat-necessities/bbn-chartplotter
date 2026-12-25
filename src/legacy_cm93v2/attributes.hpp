/*
  Copyright (c) 2026 Mikhail Grushinskiy

  Based on the CM93 support of OpenCPN, Copyright (C) 2010 by David S. Register
  and the OpenCPN developers, GPL-2.0-or-later. See NOTICE.md.
*/

#pragma once

#include "enc/feature_model.hpp"
#include "legacy_cm93v2/cell_reader.hpp"
#include "legacy_cm93v2/dictionary.hpp"

#include <functional>

namespace chart::cm93 {

// Calls visit(number, value) for the attributes of an object. The value is
// empty for a number that is not finite. A value whose type the dictionary does
// not know hides the ones after it. Returns false if not all could be read.
bool readAttributes(const CellObject& object, const Dictionary& dictionary,
                    const std::function<void(std::uint8_t, AttributeValue)>& visit);

// CM93 texts have no declared encoding. Accept UTF-8 and read the rest as Windows-1252.
[[nodiscard]] std::string utf8(std::string_view text);

} // namespace chart::cm93
