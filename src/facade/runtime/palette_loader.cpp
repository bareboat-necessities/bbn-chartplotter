/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "facade/runtime/palette_loader.hpp"
#include "enc/catalogue.hpp"

#include <SDL.h>

#include <utility>

namespace chart {

PaletteLoader::PaletteLoader(std::filesystem::path cacheDirectory, std::filesystem::path catalogue,
                             std::uint32_t wakeEvent, std::function<void()> notify)
    : cacheDirectory_(std::move(cacheDirectory)), catalogue_(std::move(catalogue)), wakeEvent_(wakeEvent), notify_(std::move(notify)),
      worker_([this](std::stop_token stop) { run(stop); }) {}

void PaletteLoader::request(ChartPalette palette) {
    const std::lock_guard lock(mutex_);
    requested_ = palette;
    update_.reset();
    changed_.notify_one();
}

std::optional<PaletteUpdate> PaletteLoader::take() {
    const std::lock_guard lock(mutex_);
    return std::exchange(update_, std::nullopt);
}

void PaletteLoader::run(std::stop_token stop) {
    std::unique_lock lock(mutex_);
    while (changed_.wait(lock, stop, [&] { return requested_.has_value(); })) {
        PaletteUpdate result{*std::exchange(requested_, std::nullopt), nullptr, {}};
        lock.unlock();
        try {
            result.atlas = loadSymbolAtlas(cacheDirectory_, catalogue_, result.palette);
        } catch (const std::exception& failure) {
            result.error = failure.what();
        }
        lock.lock();
        // A newer request replaces this result.
        if (requested_) continue;
        update_ = std::move(result);
        lock.unlock();
        if (notify_) {
            notify_();
            lock.lock();
            continue;
        }
        SDL_Event event{};
        event.type = wakeEvent_;
        SDL_PushEvent(&event);
        lock.lock();
    }
}

} // namespace chart
