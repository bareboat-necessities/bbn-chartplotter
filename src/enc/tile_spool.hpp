/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "core/chart.hpp"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <stop_token>

namespace chart {

using TileSink = std::function<void(const Tile&)>;

// Hold completed tile chunks on disk until they can be emitted in paint order.
// Each producer bounds its active tiles and emits a chunk only at a primitive
// boundary. Replay coalesces chunks of the same tile into bounded frames in
// insertion order, retaining their feature and portrayal ranges.
class TileSpool {
public:
    explicit TileSpool(const std::filesystem::path& directory, bool basicOrder = false, std::size_t extraBytes = 0);
    ~TileSpool();

    void append(const Tile& tile, std::int64_t x, std::int64_t y);
    void replay(const TileSink& sink, std::stop_token stop);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace chart
