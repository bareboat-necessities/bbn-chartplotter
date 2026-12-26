/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "core/chart.hpp"
#include "portrayal/palette.hpp"

#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <functional>
#include <mutex>
#include <optional>
#include <stop_token>
#include <string>
#include <thread>

namespace chart {

struct PaletteUpdate {
    ChartPalette palette{};
    std::shared_ptr<const SymbolAtlas> atlas;
    std::string error;
};

// Reads palette atlases on a worker thread. An atlas missing from the cache is
// drawn from the catalogue, which can take seconds. Only the latest request is
// loaded. Results are taken on the window thread, woken by an SDL user event.
class PaletteLoader {
public:
    PaletteLoader(std::filesystem::path cacheDirectory, std::filesystem::path catalogue, std::uint32_t wakeEvent,
                  std::function<void()> notify = {});
    ~PaletteLoader() = default;

    void request(ChartPalette palette);
    std::optional<PaletteUpdate> take();

private:
    void run(std::stop_token stop);

    const std::filesystem::path cacheDirectory_;
    const std::filesystem::path catalogue_;
    const std::uint32_t wakeEvent_;
    std::function<void()> notify_;
    std::mutex mutex_;
    std::condition_variable_any changed_;
    std::optional<ChartPalette> requested_;
    std::optional<PaletteUpdate> update_;
    std::jthread worker_;
};

} // namespace chart
