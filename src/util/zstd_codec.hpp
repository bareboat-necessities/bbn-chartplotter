#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace chart {

// Cache files are stored as one zstd frame. Chart meshes shrink to about a
// seventh and decompress at more than 1 GB/s, so reading them costs less
// than reading the uncompressed bytes from an SD card.
std::vector<std::uint8_t> zstdCompress(std::span<const std::uint8_t> input, int level = 3);

// Throws std::runtime_error unless the input is one frame of exactly `size` bytes.
std::vector<std::uint8_t> zstdDecompress(std::span<const std::uint8_t> input, std::size_t size);

} // namespace chart
