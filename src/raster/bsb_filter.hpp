/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "raster/bsb_chart.hpp"
#include "raster/bsb_scanlines.hpp"

#include <future>
#include <span>

namespace chart::bsb {

using Pixel = std::array<std::uint8_t, 4>;
using Palette = std::array<Pixel, 256>;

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
bool filterStrip(Scanlines& lines, const Palette& palette, std::vector<Point> grid,
                 std::span<const Point> cutline, Raster& output, unsigned first, unsigned rows,
                 RasterScaling scaling, ResourceReservation work, std::stop_token stop, FilterBatch& batch);

} // namespace chart::bsb
