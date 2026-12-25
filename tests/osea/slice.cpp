/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "osea/slice.hpp"

#include "osea/frame.hpp"

#include <bit>
#include <cmath>
#include <stdexcept>

namespace chart::test {

std::string oseaSlice(const std::vector<OseaBlock>& blocks, const osea::Bounds& bounds, unsigned views) {
    using namespace osea::source;
    const auto e7 = [](double degrees) { return static_cast<std::int32_t>(std::lround(degrees * 1e7)); };
    const osea::Point origin{e7(bounds[0]), e7(bounds[1])};
    const auto grid = osea::bands[static_cast<unsigned>(std::countr_zero(views))].grid;
    std::vector<DirectoryEntry> entries;
    std::vector<std::uint8_t> frames;
    for (const auto& block : blocks) {
        const FrameSpec spec{block.scale ? 1U : 0U, block.scale, grid, origin};
        const auto frame = encodeFrame(block.features, spec, {}, nullptr);
        const auto core = compressFrame(frame.core, 1), inspection = compressFrame(frame.inspection, 1);
        entries.push_back({static_cast<unsigned>(block.features.size()), block.scale, block.scale, layerMask(block.features),
                           bounds, static_cast<unsigned>(core.size()), static_cast<unsigned>(frame.core.size()),
                           static_cast<unsigned>(inspection.size()), static_cast<unsigned>(frame.inspection.size())});
        frames.insert(frames.end(), core.begin(), core.end());
        frames.insert(frames.end(), inspection.begin(), inspection.end());
    }
    const auto directory = encodeDirectory(entries, bounds);
    const auto packed = compressFrame(directory, 1);
    std::string bytes = "OSEA";
    const auto put = [&](std::uint32_t value, unsigned width = 4) {
        for (unsigned i = 0; i < width; ++i) bytes += static_cast<char>(value >> (8 * i));
    };
    put(7, 2);
    put(views, 2);
    for (const auto edge : bounds) put(static_cast<std::uint32_t>(e7(edge)));
    put(static_cast<std::uint32_t>(entries.size()));
    put(static_cast<std::uint32_t>(packed.size()));
    put(static_cast<std::uint32_t>(directory.size()));
    bytes.append(packed.begin(), packed.end());
    bytes.append(frames.begin(), frames.end());
    return bytes;
}

} // namespace chart::test
