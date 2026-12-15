// Copyright (c) 2026 Mikhail Grushinskiy
#pragma once

#include "core/shared_name.hpp"

#include <cstdint>
#include <string_view>

namespace chart::storage {

// Zero escapes to literal UTF-8. Dataset-local references start above the
// fixed vocabulary and are never valid as standalone SQL column values.
using Symbol = std::uint16_t;
inline constexpr Symbol firstExtension = 1024;
Symbol symbol(std::string_view name);
std::string_view spelling(Symbol id);
SharedName sharedName(Symbol id);

} // namespace chart::storage
