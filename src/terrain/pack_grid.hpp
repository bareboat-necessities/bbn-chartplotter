// Copyright (c) 2026 Mikhail Grushinskiy
#pragma once
#include "terrain/height_tile.hpp"
#include <algorithm>
#include <bit>
#include <span>

namespace chart::pack_grid {
inline constexpr std::size_t count = HeightTile::side * HeightTile::side;
inline constexpr std::size_t size = 1 + 2 * count + (count + 3) / 4;

// Differences wrap modulo 65536, including transitions to and from noData.
// Zigzag puts small differences of either sign in the low byte plane.
inline void encode(const HeightTile& tile, std::span<std::uint8_t> bytes) {
    if (bytes.size() != size) throw std::invalid_argument("Invalid terrain grid size");
    bytes[0] = 5;
    auto classes = bytes.subspan(1 + 2 * count);
    std::ranges::fill(classes, 0);
    std::uint16_t previous = 0;
    for (std::size_t i = 0; i < count; ++i) {
        const auto height = std::bit_cast<std::uint16_t>(tile.elevations[i]);
        const auto delta = static_cast<std::uint16_t>(height - previous);
        const auto value = static_cast<std::uint16_t>((delta << 1) ^ -(delta >> 15));
        bytes[1+i] = static_cast<std::uint8_t>(value);
        bytes[1+count+i] = static_cast<std::uint8_t>(value >> 8);
        classes[i/4] |= static_cast<std::uint8_t>(static_cast<unsigned>(tile.classification[i]) << (2*(i%4)));
        previous = height;
    }
}

inline bool decode(std::span<const std::uint8_t> bytes, HeightTile& tile) {
    if (bytes.size() != size || bytes[0] != 5) return false;
    const auto classes = bytes.subspan(1 + 2 * count);
    if constexpr (count % 4) {
        if (classes.back() >> (2*(count%4))) return false;
    }
    std::uint16_t height = 0;
    for (std::size_t i = 0; i < count; ++i) {
        const int value = bytes[1+i] | (bytes[1+count+i] << 8);
        height = static_cast<std::uint16_t>(height + ((value >> 1) ^ -(value & 1)));
        tile.elevations[i] = std::bit_cast<std::int16_t>(height);
        tile.classification[i] = static_cast<TerrainSurface>((classes[i/4] >> (2*(i%4))) & 3);
    }
    return true;
}
} // namespace chart::pack_grid
