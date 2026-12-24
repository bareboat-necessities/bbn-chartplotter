/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "raster/bsb_scanlines.hpp"
#include "platform/files.hpp"

#include <gdal_priv.h>

#include <algorithm>
#include <cerrno>
#include <climits>
#include <cstring>
#include <stdexcept>

namespace chart::bsb {
namespace {

// Matches the usual read-ahead of an SD card and covers a few hundred rows.
constexpr std::size_t blockBytes = 128 * 1024;
constexpr std::size_t maxRowBytes = 1024 * 1024;

bool readFully(int descriptor, std::uint8_t* output, std::size_t bytes, std::uint64_t offset) {
    while (bytes) {
        const auto count = platform::pread(descriptor, output, bytes, static_cast<platform::Offset>(offset));
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) return false;
        output += count;
        offset += static_cast<std::uint64_t>(count);
        bytes -= static_cast<std::size_t>(count);
    }
    return true;
}

std::uint32_t bigEndian(const std::uint8_t* bytes) {
    return std::uint32_t(bytes[0]) << 24 | std::uint32_t(bytes[1]) << 16 | std::uint32_t(bytes[2]) << 8 | bytes[3];
}

// Runs of a few pixels are the most common. A fixed-size fill compiles to
// one vector store on both arm64 and amd64, without a call or a loop.
inline void fillRun(std::uint8_t* output, std::uint8_t value, std::size_t count, std::size_t room) {
    if (room < 16) {
        std::memset(output, value, count);
        return;
    }
    std::memset(output, value, 16);
    if (count > 16) std::memset(output + 16, value, count - 16);
}

} // namespace

std::unique_ptr<RowFile> RowFile::open(const std::filesystem::path& path, std::uint64_t terminator,
                                       unsigned columns, unsigned rows) {
    if (!columns || !rows || columns > INT_MAX || rows > INT_MAX) return {};
    std::unique_ptr<RowFile> file(new RowFile);
    file->descriptor_ = platform::open(path, O_RDONLY | O_CLOEXEC);
    platform::FileInfo info{};
    if (file->descriptor_ < 0 || platform::fstat(file->descriptor_, &info) != 0 || info.st_size <= 0 ||
        info.st_size > INT_MAX) return {};

    // The terminator, 0x1A 0x00, precedes the number of bits per color.
    const auto bytes = static_cast<std::uint64_t>(info.st_size);
    const auto firstRow = terminator + 3;
    const auto tableBytes = std::uint64_t{rows} * 4;
    std::uint8_t bits{};
    std::uint8_t trailer[4];
    if (firstRow + tableBytes + sizeof(trailer) > bytes ||
        !readFully(file->descriptor_, &bits, 1, terminator + 2) || bits < 1 || bits > 7 ||
        !readFully(file->descriptor_, trailer, sizeof(trailer), bytes - sizeof(trailer))) return {};
    const std::uint64_t table = bigEndian(trailer);
    if (table <= firstRow || table + tableBytes > bytes - sizeof(trailer)) return {};

    std::vector<std::uint8_t> index(tableBytes);
    if (!readFully(file->descriptor_, index.data(), index.size(), table)) return {};
    file->offsets_.resize(std::size_t{rows} + 1);
    std::uint32_t longest{};
    auto previous = static_cast<std::uint32_t>(firstRow);
    for (std::size_t row = 0; row <= rows; ++row) {
        const auto offset = row < rows ? bigEndian(&index[row * 4]) : static_cast<std::uint32_t>(table);
        if (offset < previous || offset > table) return {};
        if (row) longest = std::max(longest, offset - previous);
        file->offsets_[row] = previous = offset;
    }
    if (longest > maxRowBytes) return {};
    file->columns_ = static_cast<int>(columns);
    file->limit_ = static_cast<int>(rows);
    file->colorBits_ = bits;
    file->capacity_ = std::max<std::size_t>(longest, std::min<std::uint64_t>(blockBytes, table - file->offsets_[0]));
    file->block_ = std::make_unique_for_overwrite<std::uint8_t[]>(file->capacity_);
    return file;
}

RowFile::~RowFile() {
    if (descriptor_ >= 0) platform::close(descriptor_);
}

void RowFile::decode(int row, int begin, int end, std::uint8_t* output) {
    const auto offset = offsets_[row], next = offsets_[row + 1];
    if (offset < blockBegin_ || next > blockEnd_) {
        const auto bytes = std::min<std::size_t>(capacity_, offsets_[std::max(row + 1, limit_)] - offset);
        blockBegin_ = blockEnd_ = 0;
        if (!readFully(descriptor_, block_.get(), bytes, offset)) throw IrregularRow();
        blockBegin_ = offset;
        blockEnd_ = offset + static_cast<std::uint32_t>(bytes);
    }
    const auto* in = block_.get() + (offset - blockBegin_);
    const auto* const limit = block_.get() + (next - blockBegin_);

    // Row numbers count from one, or from zero in some older files. A few
    // publishers write stray zeros in front of the number.
    unsigned marker{};
    std::uint8_t byte{};
    do {
        do {
            if (in == limit) throw IrregularRow();
            byte = *in++;
        } while (row && !marker && !byte);
        marker = marker * 128 + (byte & 0x7fU);
    } while (byte & 0x80U);
    if (marker != static_cast<unsigned>(row) && marker != static_cast<unsigned>(row) + 1) throw IrregularRow();

    const unsigned countBits = 7 - colorBits_;
    const unsigned countMask = (1U << countBits) - 1;
    int column = 0;
    bool closed = false;
    while (column < end) {
        if (in == limit) {
            // Pad a short row like GDAL, which reads on past the end of the
            // last row and of any row without a closing zero.
            if (!closed || row + 2 == static_cast<int>(offsets_.size())) throw IrregularRow();
            std::memset(output + (std::max(column, begin) - begin), 0, end - std::max(column, begin));
            return;
        }
        byte = *in++;
        closed = !byte;
        if (closed) {
            // One missing pixel is common. Otherwise a zero can separate
            // two parts of the same row.
            if (column != columns_ - 1) continue;
            output[column - begin] = 0;
            return;
        }
        const unsigned color = (byte & 0x7fU) >> countBits;
        std::uint64_t count = byte & countMask;
        while (byte & 0x80U) {
            if (in == limit || count > INT_MAX / 128) throw IrregularRow();
            byte = *in++;
            count = count * 128 + (byte & 0x7fU);
        }
        const auto stop = static_cast<int>(std::min<std::uint64_t>(column + count + 1, end));
        if (stop > begin) {
            const auto from = std::max(column, begin);
            // GDAL drops the unused first palette entry.
            fillRun(output + (from - begin), static_cast<std::uint8_t>(color ? color - 1 : 0),
                    static_cast<std::size_t>(stop - from), static_cast<std::size_t>(end - from));
        }
        column = stop;
    }
}

Scanlines::Scanlines(GDALRasterBand& band)
    : band_(&band), columns_(band.GetXSize()), rows_(band.GetYSize()) {}

Scanlines::Scanlines(std::unique_ptr<RowFile> file)
    : file_(std::move(file)), columns_(file_->columns()), rows_(file_->rows()) {}

std::size_t Scanlines::enable(std::size_t budget, ResourceReservation& memory) {
    // Limit even very large panels to 4 MiB. Do not zero-fill unused rows.
    stride_ = std::min(columns_, 4096);
    const auto rowBytes = stride_ + sizeof(Slot);
    const auto count = std::min<std::size_t>(rows_, std::min<std::size_t>(budget, 4U << 20) / rowBytes);
    const auto bytes = count * rowBytes;
    if (!bytes || !memory.tryGrow(bytes, Priority::nearbyChart)) return 0;
    slots_.resize(count);
    pixels_ = std::make_unique_for_overwrite<std::uint8_t[]>(count * stride_);
    return bytes;
}

void Scanlines::decode(int row, int begin, int end, std::span<std::uint8_t> scratch, std::uint8_t* output) {
    if (file_) {
        file_->decode(row, begin, end, output);
        return;
    }
    if (band_->ReadBlock(0, row, scratch.data()) != CE_None) {
        throw std::runtime_error("Cannot decode a BSB panel scanline");
    }
    if (output != scratch.data() + begin) std::copy_n(scratch.data() + begin, end - begin, output);
}

std::span<const std::uint8_t> Scanlines::read(int row, int begin, int end, std::span<std::uint8_t> scratch) {
    if (slots_.empty() || end - begin > stride_) {
        decode(row, begin, end, scratch, scratch.data() + begin);
        return scratch.subspan(begin, end - begin);
    }
    const auto i = row % slots_.size();
    auto& slot = slots_[i];
    auto* pixels = pixels_.get() + i * stride_;
    if (slot.row != row || begin < slot.start || end > slot.start + stride_) {
        // Tiles in one band are normally visited west to east. Also keep
        // columns to the left for the filter margin and short reversals.
        const int start = std::clamp(begin - (stride_ - (end - begin)) / 4, 0, columns_ - stride_);
        slot.row = -1;
        decode(row, start, start + stride_, scratch, pixels);
        slot = {row, start};
    }
    return {pixels + (begin - slot.start), static_cast<std::size_t>(end - begin)};
}

} // namespace chart::bsb
