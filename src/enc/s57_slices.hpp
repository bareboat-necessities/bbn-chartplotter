/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <span>
#include <stop_token>

namespace chart {

using S57SliceSelection = std::function<bool(unsigned recordName, std::uint32_t id)>;
using S57SliceConsumer = std::function<void(const std::filesystem::path&, const S57SliceSelection&)>;

// Measure the complete exchange set using the slice decoder's record estimate.
// A cell outside the working or scan budget should use the bounded slice path.
std::optional<std::size_t> wholeS57CellWorkingBytes(const std::filesystem::path& base,
    std::span<const unsigned> updates, std::size_t workingLimit, std::size_t scanBytes, std::stop_token stop);

// Each temporary exchange subset contains the selected records, every version
// of their geometry dependencies and the original update headers. Only the
// records accepted by the selection belong in the caller's output.
void visitS57Slices(const std::filesystem::path& base, const std::filesystem::path& workspace,
                    std::size_t workingBytes, std::stop_token stop, const S57SliceConsumer& consume);

enum class S57InventoryPass { coverage, extent };
using S57InventoryConsumer = std::function<bool(const std::filesystem::path&, S57InventoryPass)>;

// Visit M_COVR first, falling back to all record slices only if no coverage
// geometry was accepted by the caller.
void visitS57InventorySlices(const std::filesystem::path& base, const std::filesystem::path& workspace,
                             std::size_t workingBytes, std::stop_token stop, const S57InventoryConsumer& consume);

} // namespace chart
