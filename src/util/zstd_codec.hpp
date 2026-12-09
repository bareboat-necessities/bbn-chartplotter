/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace chart {

std::vector<std::uint8_t> zstdCompress(std::span<const std::uint8_t> input, int level = 3);

// Throws std::runtime_error unless the input is one frame of exactly `size` bytes.
std::vector<std::uint8_t> zstdDecompress(std::span<const std::uint8_t> input, std::size_t size);

} // namespace chart
