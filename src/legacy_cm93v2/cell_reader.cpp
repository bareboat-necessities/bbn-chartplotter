/*
  Copyright (c) 2026 Mikhail Grushinskiy

  Based on the CM93 support of OpenCPN, Copyright (C) 2010 by David S. Register
  and the OpenCPN developers, GPL-2.0-or-later. See NOTICE.md.
*/

#include "legacy_cm93v2/cell_reader.hpp"

#include "serde/binary.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <numbers>
#include <ranges>

namespace chart::cm93 {
namespace {

// The byte that a cell file stores for each value. This is the combined
// effect of the table and the constant in OpenCPN's decoder.
constexpr std::array<std::uint8_t, 256> substitution{
    0xc5, 0xe2, 0xd4, 0x40, 0x36, 0x65, 0xc2, 0x73, 0x5a, 0xe9, 0xac, 0x86, 0xa3, 0x0d, 0xaf, 0x9f,
    0xb1, 0x68, 0x31, 0x8d, 0x74, 0x5e, 0x72, 0xb2, 0x60, 0x66, 0xfd, 0x55, 0x0a, 0x46, 0x07, 0xa9,
    0x2f, 0x2c, 0x49, 0x3c, 0x08, 0x52, 0xf6, 0xc3, 0xd8, 0xf2, 0xf0, 0x64, 0x7c, 0x9e, 0x96, 0x06,
    0xca, 0x41, 0xeb, 0xed, 0xc8, 0x33, 0x51, 0x10, 0xa1, 0x8e, 0x87, 0x38, 0xcb, 0xa0, 0x2a, 0x02,
    0x1c, 0x12, 0xba, 0xc1, 0xcf, 0xe5, 0xa2, 0x21, 0x9c, 0x7d, 0x05, 0xa4, 0x04, 0xfc, 0xb3, 0xcd,
    0x37, 0xf5, 0xd1, 0x94, 0x47, 0xdd, 0x8c, 0x16, 0xb9, 0x89, 0x61, 0xbc, 0x01, 0xb0, 0x34, 0xa7,
    0xab, 0x00, 0xb7, 0xe8, 0x92, 0xdf, 0xff, 0x84, 0x6f, 0x6e, 0xa6, 0xdc, 0x44, 0xad, 0xe4, 0xf1,
    0xbe, 0x6c, 0x70, 0x0e, 0x53, 0x93, 0xfa, 0x91, 0xc6, 0xd3, 0x5b, 0x5d, 0x6d, 0x85, 0x0f, 0x3b,
    0x0c, 0x3f, 0x9a, 0x2e, 0x2b, 0xbd, 0x50, 0xd2, 0x27, 0xbb, 0x48, 0x56, 0x77, 0x43, 0x6a, 0x88,
    0xec, 0x67, 0x7b, 0x15, 0xd7, 0x1f, 0xc4, 0x20, 0x2d, 0x25, 0xe6, 0x32, 0x90, 0xea, 0x09, 0xe3,
    0xd5, 0xb4, 0x98, 0xb8, 0xf4, 0x9d, 0x7e, 0x9b, 0x4e, 0x5f, 0x24, 0x23, 0x58, 0x19, 0x03, 0xc9,
    0xf8, 0xef, 0xde, 0x29, 0x39, 0xd6, 0xf7, 0xd0, 0x1a, 0xae, 0x45, 0x82, 0x1b, 0x4b, 0x4d, 0x30,
    0xda, 0x8f, 0xa8, 0xe7, 0x8a, 0xf9, 0x4f, 0x81, 0x62, 0xc0, 0x5c, 0x13, 0x1e, 0x76, 0x71, 0xb5,
    0x63, 0x99, 0xaa, 0x79, 0x3e, 0xbf, 0x0b, 0x35, 0x7a, 0xce, 0x4c, 0x83, 0xc7, 0x1d, 0x97, 0x3a,
    0xcc, 0x7f, 0x8b, 0x6b, 0x28, 0x80, 0xfe, 0xa5, 0xfb, 0xe0, 0x42, 0xe1, 0x3d, 0x14, 0x57, 0x11,
    0x17, 0x75, 0x78, 0xf3, 0xd9, 0x59, 0x18, 0xdb, 0x26, 0x69, 0x95, 0x54, 0x22, 0x4a, 0xb6, 0xee,
};

constexpr auto plain = [] {
    std::array<std::uint8_t, 256> table{};
    for (unsigned value = 0; value < table.size(); ++value) table[substitution[value]] = static_cast<std::uint8_t>(value);
    return table;
}();

constexpr std::size_t prologBytes = 10;
constexpr std::size_t headerBytes = 128;
constexpr double earthRadius = 6'378'388.0; // International 1924.
constexpr double degree = std::numbers::pi / 180;
constexpr double gridSteps = 65535;

// An edge reference holds its use in the three upper bits.
constexpr unsigned edgeNumberBits = 13;
constexpr unsigned reversedEdge = 4;

// The upper half of an object's geometry byte lists what follows its geometry.
constexpr unsigned hasChildren = 0x10;
constexpr unsigned hasParent = 0x20;
constexpr unsigned hasAttributes = 0x80;

// Depths are stored in decimetres. From this value on they are whole metres.
constexpr unsigned metreSoundings = 12000;

double sounding(unsigned value) {
    return value >= metreSoundings ? value - metreSoundings : value / 10.0;
}

double latitude(double northing) {
    return (2 * std::atan(std::exp(northing / earthRadius)) - std::numbers::pi / 2) / degree;
}

[[noreturn]] void damaged(const char* reason) { throw DamagedCell(reason); }

} // namespace

void encodeBytes(std::span<std::uint8_t> bytes) {
    for (auto& byte : bytes) byte = substitution[byte];
}

void decodeBytes(std::span<std::uint8_t> bytes) {
    for (auto& byte : bytes) byte = plain[byte];
}

class Cell::Loader {
public:
    Loader(Cell& cell, std::stop_token stop) : cell_(cell), stop_(std::move(stop)) {}

    void read() {
        const serde::View file(cell_.bytes_);
        serde::Reader prolog(file.first(std::min(file.size(), prologBytes)));
        const std::uint64_t headBytes = prolog.fixed<std::uint16_t>();
        const std::uint64_t geometryBytes = prolog.fixed<std::uint32_t>();
        const std::uint64_t objectBytes = prolog.fixed<std::uint32_t>();
        if (headBytes < prologBytes + headerBytes || headBytes + geometryBytes + objectBytes != file.size()) {
            damaged("Its length does not match its header");
        }
        readHeader(serde::Reader(file.subspan(prologBytes, headerBytes)));
        // The two lengths in the prolog cover the tables together. The object
        // table simply follows the last point.
        serde::Reader tables(file.subspan(headBytes));
        readEdges(tables);
        readSoundings(tables);
        readPoints(tables);
        readObjects(tables);
    }

private:
    void readHeader(serde::Reader header) {
        header.take(4 * sizeof(double)); // The same extent in degrees.
        cell_.easting_ = header.fixed<double>();
        cell_.northing_ = header.fixed<double>();
        const auto eastingEnd = header.fixed<double>(), northingEnd = header.fixed<double>();
        edgeCount_ = header.fixed<std::uint16_t>();
        edgePoints_ = header.fixed<std::uint32_t>();
        header.take(8);
        soundingGroups_ = header.fixed<std::uint16_t>();
        header.take(8);
        pointCount_ = header.fixed<std::uint16_t>();
        header.take(4);
        objectCount_ = header.fixed<std::uint16_t>();

        for (const auto value : {cell_.easting_, cell_.northing_, eastingEnd, northingEnd}) {
            if (!std::isfinite(value)) damaged("Its position is not a number");
        }
        auto width = eastingEnd - cell_.easting_;
        if (width < 0) width += 2 * std::numbers::pi * earthRadius; // Across the antimeridian.
        const auto height = northingEnd - cell_.northing_;
        if (!std::isfinite(width) || !std::isfinite(height)) damaged("Its extent is not a number");
        const Bounds extent{cell_.easting_ / earthRadius / degree, latitude(cell_.northing_),
                            (cell_.easting_ + width) / earthRadius / degree, latitude(northingEnd)};
        if (!extent.valid() || std::abs(extent.west) > 720 || extent.east - extent.west > 360) {
            damaged("Its extent is not a place on Earth");
        }
        cell_.eastingStep_ = width / gridSteps;
        cell_.northingStep_ = height / gridSteps;
        // Cells east of 180 degrees count on to 360. The widest cells lie across
        // the antimeridian. They stay in the east, whatever the rounding.
        constexpr double tolerance = 1e-3;
        cell_.longitudeShift_ = -360 * std::ceil((extent.center().x - 180 - tolerance) / 360);
        auto& shifted = cell_.extent_;
        shifted = {extent.west + cell_.longitudeShift_, extent.south, extent.east + cell_.longitudeShift_, extent.north};
        if (std::abs(shifted.west + 180) < tolerance) shifted.west = -180;
        if (std::abs(shifted.east - 180) < tolerance) shifted.east = 180;
    }

    static GridPoint gridPoint(serde::Reader& input) {
        const auto x = input.fixed<std::uint16_t>();
        return {x, input.fixed<std::uint16_t>()};
    }

    void readEdges(serde::Reader& input) {
        auto& edges = cell_.edges;
        edges.ends.reserve(edgeCount_);
        edges.items.reserve(std::min<std::size_t>(edgePoints_, input.remaining().size() / 4));
        for (std::size_t edge = 0; edge < edgeCount_; ++edge) {
            for (auto left = input.fixed<std::uint16_t>(); left != 0; --left) edges.items.push_back(gridPoint(input));
            edges.ends.push_back(static_cast<std::uint32_t>(edges.items.size()));
        }
    }

    void readSoundings(serde::Reader& input) {
        auto& soundings = cell_.soundings;
        for (std::size_t group = 0; group < soundingGroups_; ++group) {
            for (auto left = input.fixed<std::uint16_t>(); left != 0; --left) {
                const auto position = gridPoint(input);
                soundings.items.push_back({position, sounding(input.fixed<std::uint16_t>())});
            }
            soundings.ends.push_back(static_cast<std::uint32_t>(soundings.items.size()));
        }
    }

    void readPoints(serde::Reader& input) {
        cell_.points.reserve(pointCount_);
        for (std::size_t point = 0; point < pointCount_; ++point) cell_.points.push_back(gridPoint(input));
    }

    // Offsets into the shared buffers, which grow while objects are read.
    struct Slices {
        std::size_t edge{}, edgeEnd{}, child{}, childEnd{};
    };

    void readObjects(serde::Reader& input) {
        std::vector<Slices> slices;
        slices.reserve(objectCount_);
        cell_.objects.reserve(objectCount_);
        for (std::size_t index = 0; index < objectCount_; ++index) {
            if (stop_.stop_requested()) throw std::runtime_error("CM93 reading canceled");
            CellObject object;
            object.classNumber = input.byte();
            object.index = static_cast<std::uint16_t>(index);
            const auto description = input.byte();
            constexpr unsigned recordHeader = 4;
            const auto length = input.fixed<std::uint16_t>();
            if (length < recordHeader) damaged("An object has an invalid length");
            // Reading a record cannot leave its own bytes, so one invalid
            // object does not affect the others.
            serde::Reader record(input.take(length - recordHeader));
            Slices slice{cell_.edgeUses_.size(), 0, cell_.children_.size(), 0};
            bool usable{};
            try {
                usable = readObject(object, description, record);
            } catch (const std::runtime_error&) {
            }
            if (!usable) {
                ++cell_.rejectedObjects;
                cell_.edgeUses_.resize(slice.edge);
                cell_.children_.resize(slice.child);
                continue;
            }
            slice.edgeEnd = cell_.edgeUses_.size();
            slice.childEnd = cell_.children_.size();
            slices.push_back(slice);
            cell_.objects.push_back(object);
        }
        for (std::size_t i = 0; i < slices.size(); ++i) {
            const auto& slice = slices[i];
            cell_.objects[i].edges = std::span<const EdgeUse>(cell_.edgeUses_).subspan(slice.edge, slice.edgeEnd - slice.edge);
            cell_.objects[i].children =
                std::span<const std::uint16_t>(cell_.children_).subspan(slice.child, slice.childEnd - slice.child);
        }
    }

    bool readObject(CellObject& object, unsigned description, serde::Reader& record) {
        switch (description & 0x0f) {
        case 0: break; // Only groups other objects.
        case 1:
            object.shape = Shape::point;
            object.element = record.fixed<std::uint16_t>();
            if (object.element >= cell_.points.size()) return false;
            break;
        case 2:
        case 4:
            object.shape = (description & 0x0f) == 2 ? Shape::line : Shape::area;
            // An object uses an edge once in each direction at most. Damage must
            // not repeat a long edge thousands of times.
            for (std::size_t points{}, left = record.fixed<std::uint16_t>(); left != 0; --left) {
                const unsigned reference = record.fixed<std::uint16_t>();
                const auto edge = reference & ((1U << edgeNumberBits) - 1);
                if (edge >= cell_.edges.size()) return false;
                points += cell_.edges[edge].size();
                if (points > 2 * cell_.edges.items.size()) return false;
                cell_.edgeUses_.push_back({static_cast<std::uint16_t>(edge),
                                           (reference >> edgeNumberBits & reversedEdge) != 0});
            }
            break;
        case 8:
            object.shape = Shape::soundings;
            object.element = record.fixed<std::uint16_t>();
            if (object.element >= cell_.soundings.size()) return false;
            break;
        default: return false;
        }
        if (description & hasChildren) {
            for (auto left = record.byte(); left != 0; --left) {
                const auto child = record.fixed<std::uint16_t>();
                if (child < objectCount_ && child != object.index) cell_.children_.push_back(child);
            }
        }
        if (description & hasParent) record.take(2); // The parent lists its children.
        if (description & hasAttributes) {
            object.attributeCount = record.byte();
            object.attributes = record.remaining();
        }
        return true;
    }

    Cell& cell_;
    std::stop_token stop_;
    std::size_t edgeCount_{}, edgePoints_{}, soundingGroups_{}, pointCount_{}, objectCount_{};
};

Cell::Cell(std::vector<std::uint8_t> encoded, std::stop_token stop) : bytes_(std::move(encoded)) {
    decodeBytes(bytes_);
    try {
        Loader(*this, stop).read();
    } catch (const DamagedCell&) {
        throw;
    } catch (const std::runtime_error&) {
        if (stop.stop_requested()) throw;
        // The binary reader reports only that the bytes ran out.
        throw DamagedCell("Its tables are longer than the file");
    }
}

Point Cell::position(GridPoint point, GridOffset offset) const {
    const auto longitude = (point.x * eastingStep_ + easting_) / earthRadius / degree + longitudeShift_;
    return {std::clamp(longitude, extent_.west, extent_.east) - offset.east / earthRadius / degree,
            latitude(point.y * northingStep_ + northing_ - offset.north)};
}

std::vector<std::vector<GridPoint>> Cell::rings(const CellObject& object) const {
    const bool closed = object.shape == Shape::area;
    std::vector<std::vector<GridPoint>> result(1);
    for (const auto use : object.edges) {
        const auto edge = edges[use.edge];
        auto& ring = result.back();
        const auto append = [&](GridPoint next) {
            if (ring.empty() || ring.back() != next) ring.push_back(next);
        };
        if (use.reversed) std::ranges::for_each(edge | std::views::reverse, append);
        else std::ranges::for_each(edge, append);
        if (closed && ring.size() > 1 && ring.front() == ring.back()) result.emplace_back();
    }
    // An open rest cannot bound an area.
    if (closed) result.pop_back();
    return result;
}

} // namespace chart::cm93
