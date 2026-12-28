/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "terrain/height_tile.hpp"

#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <optional>

namespace chart::terrain_trace {

using Clock = std::chrono::steady_clock;
using TimePoint = Clock::time_point;

inline const char* outputPath() noexcept {
    static const auto* path = std::getenv("CHART_API_TERRAIN_TRACE");
    return path;
}

inline bool enabled() noexcept {
    const auto* path = outputPath();
    return path && *path;
}

inline TimePoint now() noexcept { return enabled() ? Clock::now() : TimePoint{}; }

// The main thread associates selection, draw and presentation with one iteration.
inline thread_local std::uint64_t currentFrame{};

// Stage names are static string literals. Values are counts or bytes as named by the stage.
void record(const char* stage, TimePoint begin, TimePoint end, std::optional<TerrainTileId> tile,
            std::int64_t value, std::uint64_t frame = currentFrame) noexcept;

inline void instant(const char* stage, std::optional<TerrainTileId> tile = {}, std::int64_t value = 0) noexcept {
    if (const auto time = now(); time != TimePoint{}) record(stage, time, {}, tile, value);
}

inline void duration(const char* stage, TimePoint begin, std::optional<TerrainTileId> tile = {},
                     std::int64_t value = 0) noexcept {
    if (begin != TimePoint{}) record(stage, begin, Clock::now(), tile, value);
}

class Scope {
public:
    explicit Scope(const char* stage, std::optional<TerrainTileId> tile = {}) noexcept
        : begin_(now()), stage_(stage), tile_(tile) {}
    ~Scope() { duration(stage_, begin_, tile_); }
    Scope(const Scope&) = delete;
    Scope& operator=(const Scope&) = delete;

private:
    TimePoint begin_;
    const char* stage_;
    std::optional<TerrainTileId> tile_;
};

class Frame {
public:
    explicit Frame(std::uint64_t& sequence) noexcept : active_(enabled()) {
        if (active_) currentFrame = ++sequence;
    }
    ~Frame() { if (active_) currentFrame = 0; }
    Frame(const Frame&) = delete;
    Frame& operator=(const Frame&) = delete;

private:
    bool active_;
};

} // namespace chart::terrain_trace
