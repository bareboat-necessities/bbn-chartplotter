/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "charts/basemap_sources.hpp"
#include "core/chart.hpp"

#include <chrono>
#include <functional>
#include <limits>
#include <stop_token>

namespace chart {

class ResourceManager;
class WorkerPool;
struct ChartCacheReadStatistics;

// Leave room for chart downloads on the same volume during automatic installs.
inline constexpr std::uintmax_t backgroundBasemapFreeBytes = 128U << 20;

struct BasemapPreparationStats {
    bool reused{};
    std::uintmax_t preparedBytes{};
    std::size_t pages{}, frames{}, vertices{}, peakWorkingBytes{};
    std::chrono::nanoseconds elapsed{}, sourceRead{}, clipping{}, triangulation{}, compression{}, diskWrite{};
};

struct BasemapPreparationProgress {
    enum class Stage { reading, finishing, publishing };
    Stage stage;
    std::uint64_t featuresRead{}, totalFeatures{};
};
using BasemapPreparationObserver = std::function<void(const BasemapPreparationProgress&)>;

[[nodiscard]] std::filesystem::path preparedBasemapPath(const std::filesystem::path& cacheDir,
                                                       BasemapResolution resolution);
// The mesh that a store opens: the cache's own, else that of the installed world-shapes pack.
[[nodiscard]] std::filesystem::path mountedBasemapPath(const std::filesystem::path& cacheDir,
                                                       BasemapResolution resolution);
[[nodiscard]] std::filesystem::path basemapPreparationLockPath(const std::filesystem::path& cacheDir,
                                                              BasemapResolution resolution);
[[nodiscard]] std::uintmax_t preparedBasemapTemporaryBytes(const std::filesystem::path& cacheDir);
[[nodiscard]] BasemapPreparationStats prepareBasemap(const std::filesystem::path& cacheDir,
    const BasemapSource& source, std::size_t jobs, const ResourceManager& resources, std::stop_token stop = {},
    const BasemapPreparationObserver& observer = {});
[[nodiscard]] BasemapPreparationStats prepareBasemap(const std::filesystem::path& cacheDir,
    const BasemapSource& source, WorkerPool& pool, const ResourceManager& resources, std::stop_token stop = {},
    const BasemapPreparationObserver& observer = {});

struct BasemapPage {
    BasemapResolution resolution{};
    int x{}, y{};
    Bounds bounds;
    std::uint32_t subdivision{1};

    bool operator==(const BasemapPage&) const = default;
};

// Readers retain immutable SQLite snapshots across atomic replacements. Grid
// planning does not touch disk. Open this store and read its frames off the UI thread.
class BasemapMeshStore {
public:
    explicit BasemapMeshStore(const std::filesystem::path& cacheDir, const ResourceManager* resources = nullptr,
                              const BasemapMeshStore* prior = nullptr);
    ~BasemapMeshStore();

    [[nodiscard]] bool available(BasemapResolution resolution) const;
    [[nodiscard]] bool resourceLimited() const;
    [[nodiscard]] const std::string& version(BasemapResolution resolution) const;
    [[nodiscard]] const std::string& identity(BasemapResolution resolution) const;
    [[nodiscard]] const std::string& sourceFingerprint(BasemapResolution resolution) const;
    [[nodiscard]] BasemapPreparationStats statistics(BasemapResolution resolution) const;
    [[nodiscard]] std::vector<BasemapPage> pages(BasemapResolution resolution, Bounds projectedBounds,
                                                std::size_t limit, std::stop_token stop = {}) const;
    [[nodiscard]] Chart read(const BasemapPage& page, const ResourceManager* resources = nullptr,
                             std::stop_token stop = {}, ChartCacheReadStatistics* statistics = nullptr) const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace chart
