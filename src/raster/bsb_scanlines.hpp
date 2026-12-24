/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "scheduler/resource_manager.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <span>
#include <stdexcept>
#include <vector>

class GDALRasterBand;

namespace chart::bsb {

// A row that does not have the expected number and layout.
struct IrregularRow : std::runtime_error {
    IrregularRow() : std::runtime_error("Unexpected layout of a BSB panel scanline") {}
};

// Reads the run-length rows of an immutable KAP file through its own index.
// GDAL seeks to every row of the sheet when it opens one, and then decodes
// whole rows a byte at a time. Here a window reads its rows in file order in
// a few larger requests and expands just the columns it needs.
class RowFile {
public:
    // The pixel data starts after the header terminator. Returns nothing
    // unless the index table is consistent with the file.
    static std::unique_ptr<RowFile> open(const std::filesystem::path& path, std::uint64_t terminator,
                                         unsigned columns, unsigned rows);
    ~RowFile();
    RowFile(const RowFile&) = delete;
    RowFile& operator=(const RowFile&) = delete;

    // Expand the zero-based palette indices of columns [begin, end).
    void decode(int row, int begin, int end, std::uint8_t* output);

    // Do not read beyond this row until one is requested.
    void limit(int end) { limit_ = std::clamp(end, 0, rows()); }

    [[nodiscard]] int columns() const { return columns_; }
    [[nodiscard]] int rows() const { return static_cast<int>(offsets_.size()) - 1; }
    [[nodiscard]] std::size_t residentBytes() const {
        return capacity_ + offsets_.size() * sizeof(std::uint32_t);
    }

private:
    RowFile() = default;

    int descriptor_{-1};
    int columns_{};
    unsigned colorBits_{};
    // One entry per row and the end of the last one.
    std::vector<std::uint32_t> offsets_;
    int limit_{};
    std::size_t capacity_{};
    std::unique_ptr<std::uint8_t[]> block_;
    std::uint32_t blockBegin_{}, blockEnd_{};
};

// One checked-out KAP reader owns these palette indices. A GDAL block is
// an entire row, even if the caller only needs a few hundred columns.
class Scanlines {
public:
    Scanlines() = default;
    // The band must outlive this object.
    explicit Scanlines(GDALRasterBand& band);
    explicit Scanlines(std::unique_ptr<RowFile> file);

    // Keep recent rows. Returns the size of the buffer.
    std::size_t enable(std::size_t budget, ResourceReservation& memory);
    // The rows from here on are not needed yet.
    void limit(int end) { if (file_) file_->limit(end); }
    // The scratch buffer holds a full row. The result is valid until the next read.
    std::span<const std::uint8_t> read(int row, int begin, int end, std::span<std::uint8_t> scratch);

    [[nodiscard]] int columns() const { return columns_; }
    [[nodiscard]] int rows() const { return rows_; }

private:
    void decode(int row, int begin, int end, std::span<std::uint8_t> scratch, std::uint8_t* output);

    struct Slot { int row{-1}, start{}; };
    GDALRasterBand* band_{};
    std::unique_ptr<RowFile> file_;
    int columns_{}, rows_{};
    std::vector<Slot> slots_;
    std::unique_ptr<std::uint8_t[]> pixels_;
    int stride_{};
};

} // namespace chart::bsb
