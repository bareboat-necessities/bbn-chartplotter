/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "util/zstd_codec.hpp"

#include <zstd.h>

#include <memory>
#include <stdexcept>
#include <string>

namespace chart {

namespace {
std::size_t compressInto(std::span<std::uint8_t> output, std::span<const std::uint8_t> input, int level) {
    const auto size = ZSTD_compress(output.data(), output.size(), input.data(), input.size(), level);
    if (ZSTD_isError(size)) {
        throw std::runtime_error(std::string("Cannot compress cache data: ") + ZSTD_getErrorName(size));
    }
    return size;
}
} // namespace

std::vector<std::uint8_t> zstdCompress(std::span<const std::uint8_t> input, int level) {
    std::vector<std::uint8_t> output(ZSTD_compressBound(input.size()));
    output.resize(compressInto(output, input, level));
    return output;
}

std::vector<std::uint8_t> zstdCompressCompact(std::span<const std::uint8_t> input, int level) {
    const auto capacity = ZSTD_compressBound(input.size());
    auto output = std::make_unique_for_overwrite<std::uint8_t[]>(capacity);
    const auto size = compressInto({output.get(), capacity}, input, level);
    return {output.get(), output.get() + size};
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
