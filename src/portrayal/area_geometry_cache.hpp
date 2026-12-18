/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "portrayal/scene.hpp"

#include <array>
#include <filesystem>
#include <functional>
#include <memory>
#include <span>
#include <stdexcept>
#include <stop_token>

namespace chart {

class ResourceManager;

// An optional derived artifact of one immutable source generation and member.
// Chunks carry projected vertices only. The caller supplies current styles
// and pick ordinals when replaying them.
class AreaGeometryCache {
public:
    using Digest = std::array<std::uint8_t, 32>;
    using Position = std::array<float, 2>;
    static constexpr std::size_t chunkVertices = 3'072;
    using Sink = std::function<void(std::span<const Position>)>;

    class Error : public std::runtime_error {
    public:
        Error(const std::string& message, bool corrupt)
            : std::runtime_error(message), corrupt(corrupt) {}
        const bool corrupt;
    };

    AreaGeometryCache(const std::filesystem::path& file, std::stop_token stop,
                      const ResourceManager* resources = nullptr);
    ~AreaGeometryCache();
    AreaGeometryCache(const AreaGeometryCache&) = delete;
    AreaGeometryCache& operator=(const AreaGeometryCache&) = delete;

    static Digest digest(std::span<const std::uint8_t> geometry);
    bool replay(const Digest& digest, EncOrigin origin, std::size_t component, const Sink& sink);
    void append(const Digest& digest, EncOrigin origin, std::size_t component, std::size_t chunk,
                std::span<const ChartVertex> vertices);
    void complete(const Digest& digest, EncOrigin origin, std::size_t component, std::size_t chunks);
    void commit();

    [[nodiscard]] std::size_t hits() const;
    [[nodiscard]] std::size_t writes() const;

private:
    struct State;
    void openIfNeeded();
    std::filesystem::path file_;
    std::stop_token stop_;
    const ResourceManager* resources_;
    std::unique_ptr<State> state_;
};

} // namespace chart
