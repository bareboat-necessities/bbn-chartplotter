/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "raster/bsb_chart.hpp"

#include <future>
#include <span>

class GDALRasterBand;

namespace chart::bsb {

using Pixel = std::array<std::uint8_t, 4>;
using Palette = std::array<Pixel, 256>;

// One checked-out KAP reader owns these palette indices. A GDAL block is
// an entire row, even if the caller only needs a few hundred columns.
class Scanlines {
public:
    std::size_t enable(unsigned width, unsigned height, std::size_t budget, ResourceReservation& memory);
    std::span<const std::uint8_t> read(GDALRasterBand& band, int row, int begin, int end,
                                       std::span<std::uint8_t> scratch);

private:
    struct Slot { int row{-1}, start{}; };
    std::vector<Slot> slots_;
    std::unique_ptr<std::uint8_t[]> pixels_;
    int stride_{};
};

// The reader projects and decodes serially. Only CPU filtering of disjoint
// output rows can run on spare workers. Always drain before returning pixels.
class FilterBatch {
public:
    explicit FilterBatch(WorkerPool* pool);
    ~FilterBatch();
    bool available();
    bool submit(std::packaged_task<bool()> task);
    bool finish();

private:
    struct Pending {
        Scheduler::JobId id{};
        std::shared_ptr<std::packaged_task<bool()>> task;
        std::future<bool> result;
    };
    WorkerPool* workers_;
    std::array<Pending, 3> pending_;
    std::size_t count_{}, limit_{};
};

// Grid nodes are inverse-projected pixel corners, including a one-cell
// neighborhood on all sides. The cutline is in output pixel coordinates.
bool filterStrip(GDALRasterBand& band, const Palette& palette, std::vector<Point> grid,
                 std::span<const Point> cutline, Raster& output, unsigned first, unsigned rows,
                 RasterScaling scaling, ResourceReservation work, std::stop_token stop, Scanlines& lines,
                 FilterBatch& batch);

} // namespace chart::bsb
