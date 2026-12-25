/*
  Copyright (c) 2026 Mikhail Grushinskiy

  Based on the CM93 support of OpenCPN, Copyright (C) 2010 by David S. Register
  and the OpenCPN developers, GPL-2.0-or-later. See NOTICE.md.
*/

#pragma once

#include "core/chart.hpp"

#include <cstdint>
#include <optional>
#include <span>
#include <stdexcept>
#include <stop_token>
#include <vector>

namespace chart::cm93 {

// A cell file whose tables do not add up.
class DamagedCell : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

// Grid coordinates within the cell, 0 to 65535 from its south-west corner.
struct GridPoint {
    std::uint16_t x{}, y{};
    bool operator==(const GridPoint&) const = default;
};

// Projected metres to take off a position.
struct GridOffset {
    double east{}, north{};
    bool operator==(const GridOffset&) const = default;
};

struct GridSounding {
    GridPoint position;
    double depth{}; // Metres.
};

// Lists of different lengths in one allocation.
template<class T>
struct GroupedList {
    std::vector<T> items;
    std::vector<std::uint32_t> ends;

    [[nodiscard]] std::size_t size() const { return ends.size(); }
    [[nodiscard]] std::span<const T> operator[](std::size_t group) const {
        const auto first = group ? ends[group - 1] : 0U;
        return std::span(items).subspan(first, ends[group] - first);
    }
};

enum class Shape : std::uint8_t { none, point, line, area, soundings };

struct EdgeUse {
    std::uint16_t edge{};
    bool reversed{};
};

struct CellObject {
    std::uint8_t classNumber{};
    Shape shape{Shape::none};
    std::uint16_t element{};              // The point or the group of soundings.
    std::span<const EdgeUse> edges;       // Of a line or an area, in drawing order.
    std::span<const std::uint16_t> children; // Objects that belong to this one.
    std::uint8_t attributeCount{};
    std::span<const std::uint8_t> attributes; // Encoded values.
    std::uint16_t index{};                // Position in the table, which children refer to.
};

// The contents of one cell file. Objects refer to the buffers of the cell.
class Cell {
public:
    // Decodes the bytes of a file. Throws DamagedCell if its tables do not fit.
    Cell(std::vector<std::uint8_t> encoded, std::stop_token stop);
    Cell(const Cell&) = delete;
    Cell& operator=(const Cell&) = delete;

    GroupedList<GridPoint> edges;
    GroupedList<GridSounding> soundings;
    std::vector<GridPoint> points;
    std::vector<CellObject> objects;
    // Objects left out because they refer to geometry that the cell lacks.
    std::size_t rejectedObjects{};

    // Geographic extent. The east longitude can exceed 180 degrees.
    [[nodiscard]] const Bounds& extent() const { return extent_; }
    // Longitude and latitude in degrees. The longitude continues beyond 180
    // degrees like the extent.
    [[nodiscard]] Point position(GridPoint point, GridOffset offset = {}) const;
    // The grid points of a line or an area in drawing order. Neighbouring edges
    // share a point, which is kept once. A line has one ring. An area has one
    // for each closed run of edges, the outer boundary first.
    [[nodiscard]] std::vector<std::vector<GridPoint>> rings(const CellObject& object) const;

private:
    class Loader;

    std::vector<std::uint8_t> bytes_;
    std::vector<EdgeUse> edgeUses_;
    std::vector<std::uint16_t> children_;
    Bounds extent_;
    // Spherical Mercator metres of the grid.
    double easting_{}, northing_{}, eastingStep_{}, northingStep_{};
    double longitudeShift_{};
};

// Turns plain bytes into the substitution that cell files use, and back.
void encodeBytes(std::span<std::uint8_t> bytes);
void decodeBytes(std::span<std::uint8_t> bytes);

} // namespace chart::cm93
