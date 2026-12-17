/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "platform/files.hpp"
#include "downloader/http_fetch.hpp"

#include <gdal_priv.h>

#include <algorithm>
#include <array>
#include <bit>
#include <charconv>
#include <cstring>
#include <fstream>
#include <memory>
#include <span>
#include <string_view>
#include <vector>

namespace chart::ibcao_detail {
namespace range_detail {

inline constexpr std::string_view vsi = "/vsicurl/";
inline constexpr std::string_view ceda = "https://dap.ceda.ac.uk/bodc/gebco/ibcao/ibcao_v5.2/";
inline constexpr int maxWindowEdge = 256;
inline constexpr std::size_t maxPartHeader = 256;

inline bool consume(std::string_view& input, std::string_view prefix) {
    if (!input.starts_with(prefix)) return false;
    input.remove_prefix(prefix.size());
    return true;
}

inline bool readInteger(const char* text, std::uint64_t& value) {
    if (!text) return false;
    const auto end = text + std::strlen(text);
    const auto parsed = std::from_chars(text, end, value);
    return parsed.ec == std::errc{} && parsed.ptr == end;
}

inline bool hasContentRange(std::string_view headers, std::string_view expected) {
    constexpr std::string_view name = "content-range:";
    bool found = false;
    while (!headers.empty()) {
        const auto newline = headers.find("\r\n");
        auto line = headers.substr(0, newline);
        headers = newline == headers.npos ? std::string_view{} : headers.substr(newline + 2);
        if (line.size() >= name.size() &&
            std::ranges::equal(line.substr(0, name.size()), name, [](char a, char b) {
                return (a >= 'A' && a <= 'Z' ? a + ('a' - 'A') : a) == b;
            })) {
            line.remove_prefix(name.size());
            while (!line.empty() && (line.front() == ' ' || line.front() == '\t')) line.remove_prefix(1);
            if (found || line != expected) return false;
            found = true;
        }
    }
    return found;
}

inline bool copyRows(std::string_view body, std::string_view type, std::span<const std::string> ranges,
                     std::uint64_t objectSize, std::size_t rowBytes, void* destination, std::stop_token stop) {
    if (!consume(type, "multipart/byteranges; boundary=") || type.empty() || type.size() > 70 ||
        !std::ranges::all_of(type, [](char c) {
            return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                   (c >= '0' && c <= '9') || c == '-' || c == '_';
        })) return false;
    const auto marker = "--" + std::string(type);
    const auto suffix = '/' + std::to_string(objectSize);
    std::vector<std::string_view> pixels;
    pixels.reserve(ranges.size());
    consume(body, "\r\n");
    for (const auto& range : ranges) {
        if (stop.stop_requested() || !consume(body, marker) || !consume(body, "\r\n")) return false;
        const auto headerEnd = body.find("\r\n\r\n");
        if (headerEnd > maxPartHeader ||
            !hasContentRange(body.substr(0, headerEnd), "bytes " + range + suffix)) return false;
        body.remove_prefix(headerEnd + 4);
        if (body.size() < rowBytes) return false;
        pixels.push_back(body.substr(0, rowBytes));
        body.remove_prefix(rowBytes);
        if (!consume(body, "\r\n")) return false;
    }
    if (!consume(body, marker) || !consume(body, "--") ||
        (!body.empty() && body != "\r\n") || stop.stop_requested()) return false;
    auto* output = static_cast<char*>(destination);
    for (const auto row : pixels) {
        std::memcpy(output, row.data(), rowBytes);
        output += rowBytes;
    }
    return true;
}

struct StagedRanges {
    std::filesystem::path path;

    ~StagedRanges() {
        std::error_code ignored;
        std::filesystem::remove(path, ignored);
    }
};

} // namespace range_detail

// The official grids store uncompressed rows. Fetching just their needed
// columns saves a full strip per output row, with one request per source.
// The caller still has GDAL RasterIO for endpoints that reject multipart.
inline bool readExactRows(GDALRasterBand& band, const std::string& vsiPath, std::array<int, 4> window,
                          void* data, const std::filesystem::path& destination, std::stop_token stop) {
    using namespace range_detail;
    if constexpr (std::endian::native != std::endian::little) return false;
    std::string_view url(vsiPath);
    const auto [x, y, width, height] = window;
    if (!consume(url, vsi) || !url.starts_with(ceda) || !data || stop.stop_requested() || x < 0 || y < 0 ||
        width < 1 || width > maxWindowEdge || height < 2 || height > maxWindowEdge ||
        x > band.GetXSize() - width || y > band.GetYSize() - height) return false;

    constexpr std::uint64_t depthObjectSize = 846'897'673;
    constexpr std::uint64_t typeObjectSize = 3'387'589'573;
    const auto format = band.GetRasterDataType();
    const bool depth = format == GDT_Float32 && band.GetXSize() == 14'550 && band.GetYSize() == 14'550;
    const bool type = format == GDT_Byte && band.GetXSize() == 58'200 && band.GetYSize() == 58'200;
    auto* source = band.GetDataset();
    int blockWidth{}, blockHeight{};
    band.GetBlockSize(&blockWidth, &blockHeight);
    if ((!depth && !type) || !source || source->GetMetadataItem("COMPRESSION", "IMAGE_STRUCTURE") ||
        blockWidth != band.GetXSize() || blockHeight != 1) return false;

    const std::unique_ptr<VSILFILE, decltype(&VSIFCloseL)> header(VSIFOpenL(chart::platform::narrow(vsiPath).c_str(), "rb"), VSIFCloseL);
    std::array<char, 2> order{};
    if (!header || VSIFReadL(order.data(), 1, order.size(), header.get()) != order.size() ||
        order != std::array{'I', 'I'}) return false;

    const auto objectSize = depth ? depthObjectSize : typeObjectSize;
    const std::uint64_t pixelBytes = depth ? 4 : 1;
    const auto rowBytes = width * pixelBytes;
    std::vector<std::string> ranges;
    ranges.reserve(height);
    HttpFetchOptions options;
    options.timeoutSeconds = 12;
    options.lowSpeedSeconds = 6;
    std::uint64_t previousEnd{};
    for (int row = y; row < y + height; ++row) {
        if (stop.stop_requested()) return false;
        const auto index = "_0_" + std::to_string(row);
        std::uint64_t length{}, offset{};
        if (!readInteger(band.GetMetadataItem(("BLOCK_SIZE" + index).c_str(), "TIFF"), length) ||
            !readInteger(band.GetMetadataItem(("BLOCK_OFFSET" + index).c_str(), "TIFF"), offset) ||
            length != blockWidth * pixelBytes || offset > objectSize - length || offset < previousEnd) return false;
        previousEnd = offset + length;
        const auto first = offset + x * pixelBytes;
        ranges.push_back(std::to_string(first) + '-' + std::to_string(first + rowBytes - 1));
        if (!options.range.empty()) options.range += ',';
        options.range += ranges.back();
    }
    const StagedRanges staged{std::filesystem::path(destination).concat(".multipart")};
    const auto cap = height * (rowBytes + maxPartHeader + 80) + 80;
    HttpFetchResult result;
    try {
        fetchHttps(std::string(url), staged.path, cap, stop, options, result);
    } catch (const std::runtime_error&) {
        return false;
    }
    if (result.status != 206 || result.bytes > cap ||
        (result.contentLength >= 0 && static_cast<std::uint64_t>(result.contentLength) != result.bytes)) return false;
    std::string body(result.bytes, '\0');
    std::ifstream input(staged.path, std::ios::binary);
    return input.read(body.data(), static_cast<std::streamsize>(body.size())) &&
           input.peek() == std::char_traits<char>::eof() &&
           copyRows(body, result.contentType, ranges, objectSize, rowBytes, data, stop);
}

} // namespace chart::ibcao_detail
