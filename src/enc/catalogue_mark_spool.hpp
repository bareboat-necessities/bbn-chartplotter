/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "portrayal/scene.hpp"

#include <filesystem>
#include <functional>
#include <memory>
#include <span>
#include <stop_token>

namespace chart {

struct ChartOneLabel;

// Pending points are grouped on disk by exact position. This keeps relayed
// light sectors, duplicate names, and topmarks in the same portrayal context.
class CatalogueMarkSpool {
public:
    CatalogueMarkSpool(const std::filesystem::path& directory, std::stop_token stop, std::size_t extraKiB = 0);
    ~CatalogueMarkSpool();

    void append(EncPoint point, bool deferred = false);
    void append(Sounding sounding);
    void forEachBatch(float compilationScale, const std::function<void(EncScene&)>& portray,
                      std::stop_token stop);
    std::int64_t appendChartOneLabel(const ChartOneLabel& label);
    void placeChartOneLabels(float compilationScale, std::stop_token stop);
    void appendLightQuads(std::uint64_t source, std::span<const ChartVertex> vertices,
                          const VisibilityMetadata& visibility, const VisibilityController& controller,
                          const std::optional<Point>& displayAnchor);
    void appendSymbol(const SymbolInstance& symbol, std::optional<ReliefKind> relief, std::int64_t chartOneLabel = 0);
    void replayLightQuads(
        const std::function<void(std::span<const ChartVertex, 6>, const VisibilityMetadata&,
                                 const VisibilityController&, const std::optional<Point>&)>& consume,
        std::stop_token stop);
    void replaySymbols(const std::function<void(const SymbolInstance&, std::optional<ReliefKind>)>& consume,
                       std::stop_token stop);

    static constexpr std::uint64_t fogOrderOffset = 1ULL << 61;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace chart
