/*
  Copyright (c) 2026 Mikhail Grushinskiy

  Based on the CM93 support of OpenCPN, Copyright (C) 2010 by David S. Register
  and the OpenCPN developers, GPL-2.0-or-later. See NOTICE.md.
*/

#pragma once

#include "enc/feature_model.hpp"
#include "legacy_cm93v2/cell_reader.hpp"
#include "legacy_cm93v2/dictionary.hpp"

#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace chart::cm93 {

// One value for all cells that this reader converts in the same way. Raise it
// with any change that a prepared chart should pick up.
inline constexpr std::string_view conversionVersion = "cm93-s101-2";

// What the catalogue and the dataset metadata say about a file.
struct CellDescription {
    std::vector<Bounds> coverage;
    std::string issueDate; // YYYYMMDD of the newest coverage, if any.
    double offset{};       // Metres of the largest position offset that the file states.
};

[[nodiscard]] CellDescription describe(const Cell& cell, const Dictionary& dictionary, bool applyOffsets = false);

struct ConversionResult {
    std::size_t objects{};
    std::size_t rejected{};       // Without usable geometry.
    std::size_t partAttributes{}; // Objects that lost some attributes.
    // Objects by CM93 class that are stored without anything to draw.
    std::map<std::string, std::size_t> undrawn;
};

// Converts the objects of one file to the S-101 feature model.
//
// CM93 took over the classes and attributes of S-57, so the objects become
// S-57 records first and go through the same S-65 crosswalk as an ENC. The
// source attributes keep the S-57 spelling, the original class of a replaced
// object and everything that S-101 does not have. Text and lines of classes
// that S-57 does not have become NEWOBJ records with their S-52 instructions.
// The edges stay shared between neighbouring areas, which the safety contour
// depends on.
class Converter {
public:
    Converter(std::string cell, const Dictionary& dictionary, const ChartRecordConsumer& consume, std::stop_token stop,
              bool applyOffsets = false)
        : cell_(std::move(cell)), dictionary_(dictionary), consume_(consume), stop_(std::move(stop)),
          applyOffsets_(applyOffsets) {}

    void convert(char part, const Cell& cell);
    [[nodiscard]] const ConversionResult& result() const { return result_; }

private:
    class Part;

    std::string cell_;
    const Dictionary& dictionary_;
    const ChartRecordConsumer& consume_;
    std::stop_token stop_;
    bool applyOffsets_{};
    ConversionResult result_;
    // Record numbers are unique in the dataset, not only in one file.
    std::int64_t nodes_{}, edges_{}, objects_{};
};

} // namespace chart::cm93
