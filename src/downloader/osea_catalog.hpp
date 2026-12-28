/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/
#pragma once

#include "downloader/chart_provider.hpp"
#include "downloader/http_fetch.hpp"
#include "scheduler/scheduler.hpp"
#include <nlohmann/json.hpp>

namespace chart {

// The shared viewport has six ENC usage bands. OSEA ends at Harbor.
unsigned oseaViewportBand(unsigned usage);

inline constexpr std::string_view oseaCatalogUrl =
    "https://github.com/bareboat-necessities/osm-chart-tiles/releases/download/tiles-europe-catalog-v7/charts.json.zst";

struct OseaPack {
    std::string id, url;
    std::uint64_t bytes;
    bool releaseComplete{true};
    std::shared_ptr<const nlohmann::json> hydrography{};
};

struct OseaSlice {
    std::uint32_t offset{}, length{};
    std::uint64_t featureCount{};
    std::array<std::uint8_t, 32> digest;
    std::shared_ptr<const OseaPack> pack;
    Bounds display;
    unsigned viewMask{};
    std::string depthSha256{};
    std::uint64_t depthBytes{};
    std::filesystem::path depthPath{};
    bool localEvaluation{};
    std::string depthSource{}, depthDatum{};
    // A published companion is one range of a larger regional file.
    std::shared_ptr<const OseaPack> depthPack{};
    std::uint64_t depthOffset{};
    // Only for a modeled companion borrowed from the enclosing chart.
    std::string depthTile{};
};

// Installed generations can be re-portrayed without the remote catalog.
std::string oseaContextFromVersion(std::string_view version);
std::vector<ProviderCell> readOseaCatalogue(const std::filesystem::path&, std::stop_token);
// One small centre sheet while the first detailed pack is still in flight.
std::string oseaPreview(const ProviderCatalogue&, const ChartViewport&, std::stop_token);
// Bound speculation by both tile count and distinct cold packs.
struct OseaReadAhead {
    std::vector<std::string> cells;
    std::string downloadPack;
};
OseaReadAhead oseaReadAhead(const ProviderCatalogue&, const std::filesystem::path& cache,
                            const ChartViewport&, unsigned prefetchNm, std::stop_token,
                            ChartMotion motion = {}, bool online = false);
bool cachedOseaSource(const std::filesystem::path&, const OseaSlice&, std::stop_token);
bool cachedOseaSlice(const std::filesystem::path&, const ProviderCell&, std::stop_token);
bool validOseaRange(const HttpFetchResult&, std::uint64_t, std::uint64_t, std::uint64_t);
using OseaTransfer = std::function<void(const std::string&, const std::filesystem::path&, std::uint64_t,
                                        std::stop_token, const HttpFetchOptions&, HttpFetchResult&)>;
bool fetchOseaRange(const std::filesystem::path&, const std::filesystem::path&, const ProviderCell&,
                    std::vector<const ProviderCell*>, std::stop_token, const OseaTransfer& transfer = {});
void cacheOseaDepth(const ProviderCell&, bool offline, std::stop_token,
                    const ResourceManager* resources = nullptr, Priority priority = currentJobPriority(),
                    const OseaTransfer& transfer = {});
void validateOseaPack(const std::filesystem::path&, const ProviderCell&, std::stop_token);
// Use the returned descriptor while preparing this tile. Its version follows
// the verified staging directory, independent of subsequent cache downloads.
ProviderCell extractOseaTile(const std::filesystem::path& pack, const ProviderCell& cell,
                             const std::filesystem::path& target, std::stop_token,
                             const ResourceManager* resources = nullptr);

} // namespace chart
