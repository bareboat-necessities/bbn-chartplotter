/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>

namespace chart {

// A cached OSEA job can keep both buffers until portrayal finishes.
inline constexpr std::size_t recordBufferBytes = 8U << 20;
inline constexpr std::size_t encodedCellBytes = 2U << 20;
inline constexpr std::size_t oseaPortrayalBytes = 28U << 20;

inline std::size_t cachedPreparationBudget(std::size_t baseline, unsigned workers, std::uint64_t physical) {
    // Allow 10 MiB for typical decoder/workspace use in addition to the
    // optional buffers. Dense tiles are charged by actual slice size below.
    constexpr auto perWorker = recordBufferBytes + oseaPortrayalBytes + encodedCellBytes + (10U << 20);
    const auto target = std::min<std::size_t>(1024U << 20, std::min(workers, 64U) * perWorker);
    return std::max(baseline, static_cast<std::size_t>(std::min<std::uint64_t>(target, physical / 8)));
}

// Coordinator only. Do not post workers to wait on the short interactive
// reservation timeout. Always try one tile, even if it has to spill buffers
// or report that its decoder alone exceeds the user's limit.
class CachedPreparationWindow {
public:
    explicit CachedPreparationWindow(std::size_t budget, bool background = false)
        : budget_(background ? budget - budget / 4 : budget),
          buffers_(encodedCellBytes + (budget >= (128U << 20) ?
              recordBufferBytes + (background ? (12U << 20) : oseaPortrayalBytes) : 0)) {}

    bool admit(std::size_t decoder) {
        if (!budget_ || !decoder) return true;
        const auto bytes = estimate(decoder);
        if (busy_ && bytes > budget_ - std::min(budget_, buffers_, busy_)) return false;
        busy_ += bytes;
        return true;
    }

    void release(std::size_t decoder) {
        if (budget_ && decoder) busy_ -= estimate(decoder);
    }

private:
    std::size_t estimate(std::size_t decoder) const {
        return decoder + buffers_;
    }
    std::size_t budget_, buffers_, busy_{};
};

} // namespace chart
