/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include <osea/reader.hpp>

#include <string>
#include <vector>

namespace chart::test {

struct OseaBlock {
    std::vector<osea::Feature> features;
    unsigned scale{}; // Zero for the land and water surface.
};

// The bytes of an OSEA 7 slice, as the chart generator writes them.
std::string oseaSlice(const std::vector<OseaBlock>& blocks, const osea::Bounds& bounds, unsigned views);

} // namespace chart::test
