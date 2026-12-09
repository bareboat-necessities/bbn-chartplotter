/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "util/zstd_codec.hpp"

#include <zstd.h>

#include <stdexcept>
#include <string>

namespace chart {

std::vector<std::uint8_t> zstdCompress(std::span<const std::uint8_t> input, int level) {
    std::vector<std::uint8_t> output(ZSTD_compressBound(input.size()));
    const auto size = ZSTD_compress(output.data(), output.size(), input.data(), input.size(), level);
    if (ZSTD_isError(size)) {
        throw std::runtime_error(std::string("Cannot compress cache data: ") + ZSTD_getErrorName(size));
    }
    output.resize(size);
    return output;
}

std::vector<std::uint8_t> zstdDecompress(std::span<const std::uint8_t> input, std::size_t size) {
    if (ZSTD_findFrameCompressedSize(input.data(), input.size()) != input.size() ||
        ZSTD_getFrameContentSize(input.data(), input.size()) != size) {
        throw std::runtime_error("Invalid compressed cache data");
    }
    std::vector<std::uint8_t> output(size);
    const auto written = ZSTD_decompress(output.data(), output.size(), input.data(), input.size());
    if (ZSTD_isError(written) || written != size) {
        throw std::runtime_error("Cannot decompress cache data");
    }
    return output;
}

} // namespace chart
