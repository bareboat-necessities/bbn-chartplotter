/*
  Copyright (c) 2026 Mikhail Grushinskiy

  Based on the CM93 support of OpenCPN, Copyright (C) 2010 by David S. Register
  and the OpenCPN developers, GPL-2.0-or-later. See NOTICE.md.
*/

#pragma once

#include "legacy_cm93v2/cell_reader.hpp"
#include "legacy_cm93v2/dictionary.hpp"

#include <vector>

namespace chart::cm93 {

// The distance from WGS 84 that a cell states for its coverage areas in the
// attributes _wgsox and _wgsoy.
//
// OpenCPN took these offsets off all positions until March 2011. Since then it
// only lists them and moves a chart by the offset that the user enters. BBN
// applies them on request only, with the sign and unit that OpenCPN used.
class Offsets {
public:
    Offsets(const Cell& cell, const Dictionary& dictionary);

    // Metres of the largest offset, or zero if none is worth mentioning.
    [[nodiscard]] double largest() const;
    // The offset of the coverage area around a position.
    [[nodiscard]] GridOffset at(GridPoint position) const;
    // The offset of an object as a whole, so that it keeps its shape.
    [[nodiscard]] GridOffset of(const CellObject& object, GridPoint centre) const;

private:
    struct Area {
        std::uint16_t object{};
        GridOffset offset;
        std::vector<GridPoint> boundary;
    };
    std::vector<Area> areas_;
    bool uniform_{};
};

// The middle of the rectangle around some points.
[[nodiscard]] GridPoint centreOf(const std::vector<std::vector<GridPoint>>& rings);

} // namespace chart::cm93
