/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <istream>
#include <limits>
#include <vector>

namespace chart::relief_detail {

// The classic NetCDF reader can zero-fill a short data section without
// reporting a read error. Check the on-disk extents declared by the CDF-1,
// CDF-2 or CDF-5 header before using GDAL to read the grid itself.
class NetcdfExtent {
public:
    NetcdfExtent(std::istream& input, std::uint64_t size, unsigned version)
        : input_(input), size_(size), headerBudget_(std::min(size - 4, std::uint64_t{1} << 20)),
          countWidth_(version == 5 ? 8 : 4), offsetWidth_(version == 1 ? 4 : 8) {}

    [[nodiscard]] bool complete() {
        try {
            const auto records = count();
            std::vector<std::uint64_t> dimensions;
            for (auto remaining = list(10); remaining > 0; --remaining) {
                name();
                dimensions.push_back(count());
            }
            attributes();

            std::uint64_t firstData = size_;
            std::uint64_t recordStart{}, recordStride{}, lastRecordBytes{}, recordVariables{};
            const auto variables = list(11);
            for (auto remaining = variables; remaining > 0; --remaining) {
                name();
                bool record = false;
                std::uint64_t elements = 1;
                const auto rank = count();
                if (rank > headerBudget_ / countWidth_) throw Invalid{};
                for (std::uint64_t axis = 0; axis < rank; ++axis) {
                    const auto dimension = count();
                    if (dimension >= dimensions.size()) throw Invalid{};
                    const auto length = dimensions[dimension];
                    if (axis == 0 && length == 0) record = true;
                    else elements = product(elements, length);
                }
                attributes();
                const auto bytes = product(elements, typeWidth());
                const auto padded = paddedSize(bytes);
                if (count() != padded) throw Invalid{};
                const auto offset = read(offsetWidth_);
                if (offset > size_) throw Invalid{};
                firstData = std::min(firstData, offset);
                if (record) {
                    if (recordVariables++ == 0) recordStart = offset;
                    if (offset != recordStart + recordStride || padded > size_ - recordStride) throw Invalid{};
                    recordStride += padded;
                    lastRecordBytes = bytes;
                } else if (bytes > size_ - offset) {
                    throw Invalid{};
                }
            }
            if (variables == 0 || firstData < position_) return false;
            if (recordVariables == 0) return true;
            // The only record variable has no inter-record padding.
            if (recordVariables == 1) recordStride = lastRecordBytes;
            const auto remaining = size_ - recordStart;
            const auto streaming = countWidth_ == 4 ? std::numeric_limits<std::uint32_t>::max()
                                                     : std::numeric_limits<std::uint64_t>::max();
            return records == streaming ? remaining % recordStride == 0 : records <= remaining / recordStride;
        } catch (const Invalid&) {
            return false;
        }
    }

private:
    struct Invalid {};

    std::uint64_t read(unsigned width) {
        if (width > headerBudget_) throw Invalid{};
        std::array<unsigned char, 8> bytes{};
        if (!input_.read(reinterpret_cast<char*>(bytes.data()), width)) throw Invalid{};
        position_ += width;
        headerBudget_ -= width;
        std::uint64_t result{};
        for (unsigned i = 0; i < width; ++i) result = (result << 8) | bytes[i];
        return result;
    }

    std::uint64_t count() { return read(countWidth_); }

    std::uint64_t list(unsigned tag) {
        const auto actual = read(4);
        const auto entries = count();
        if ((actual != tag && (actual != 0 || entries != 0)) || entries > headerBudget_ / countWidth_) {
            throw Invalid{};
        }
        return entries;
    }

    std::uint64_t product(std::uint64_t left, std::uint64_t right) const {
        if (right == 0 || left > size_ / right) throw Invalid{};
        return left * right;
    }

    static std::uint64_t paddedSize(std::uint64_t bytes) { return (bytes + 3) & ~std::uint64_t{3}; }

    void skip(std::uint64_t bytes) {
        if (bytes > headerBudget_ || !input_.seekg(static_cast<std::streamoff>(bytes), std::ios::cur)) throw Invalid{};
        position_ += bytes;
        headerBudget_ -= bytes;
    }

    void name() {
        const auto length = count();
        if (length == 0 || length > headerBudget_) throw Invalid{};
        skip(paddedSize(length));
    }

    unsigned typeWidth() {
        constexpr std::array<unsigned, 11> widths{1, 1, 2, 4, 4, 8, 1, 2, 4, 8, 8};
        const auto type = read(4);
        if (type == 0 || type > widths.size()) throw Invalid{};
        return widths[type - 1];
    }

    void attributes() {
        for (auto remaining = list(12); remaining > 0; --remaining) {
            name();
            const auto width = typeWidth();
            skip(paddedSize(product(count(), width)));
        }
    }

    std::istream& input_;
    std::uint64_t size_;
    std::uint64_t headerBudget_;
    unsigned countWidth_, offsetWidth_;
    std::uint64_t position_{4};
};

} // namespace chart::relief_detail
