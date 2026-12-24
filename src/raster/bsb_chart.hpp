/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "charts/geographic_coverage.hpp"
#include "core/raster.hpp"
#include "scheduler/resource_manager.hpp"

#include <filesystem>
#include <memory>
#include <optional>
#include <stop_token>
#include <string>

namespace chart {

class WorkerPool;

inline constexpr std::uint32_t maxBsbWindowEdge = 4096;
inline constexpr std::uint64_t maxBsbWindowPixels = 8'388'608;

struct BsbMetadata {
    std::string title;
    std::string chartNumber;
    std::string edition;
    std::string revision;
    std::string editionDate;
    std::string notice;
    std::string noticeDate;
    std::string soundingDatum;
    std::string horizontalDatum;
    std::string projection;
    unsigned compilationScale{};
    std::string depthUnits{};
    std::uint32_t columns{}, rows{};
    CoveragePolygon coverage;
    // A conservative lower bound for useful Web Mercator sampling, or zero
    // when the panel calibration cannot establish one.
    double minimumProjectedMetresPerPixel{};
};

struct BsbWindow {
    ResourceReservation memory;
    Raster raster;
};

// One local KAP panel. Open an immutable, validated exchange-set member.
// A GDAL handle is used by one worker at a time for successive windows.
class BsbChart {
public:
    static std::unique_ptr<BsbChart> open(const std::filesystem::path& path,
        const ResourceManager* resources = nullptr, std::stop_token stop = {});
    ~BsbChart();

    [[nodiscard]] const BsbMetadata& metadata() const;

    // Bounds are Web Mercator metres in the viewport's world copy. Pixels
    // outside the chart's cutline or decoded data are transparent.
    [[nodiscard]] std::optional<BsbWindow> readWindow(Bounds bounds, std::uint32_t width,
        std::uint32_t height, std::stop_token stop = {},
        RasterScaling scaling = RasterScaling::original);

private:
    friend class BsbReaderCache;
    enum class VsiBuffer { defaultConfig, bounded, disabled };
    enum class Decoder { direct, driver };
    static std::unique_ptr<BsbChart> openPanel(const std::filesystem::path& path, const ResourceManager* resources,
        std::stop_token stop, VsiBuffer buffering, Decoder decoder = Decoder::direct);
    std::optional<BsbWindow> renderWindow(Bounds bounds, std::uint32_t width, std::uint32_t height,
        std::stop_token stop, RasterScaling scaling);
    struct Impl;
    explicit BsbChart(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> impl_;
};

// Reuses open readers for immutable generation members. Each read has
// exclusive access to its GDAL dataset, even when workers share this cache.
class BsbReaderCache {
public:
    explicit BsbReaderCache(const ResourceManager* resources = nullptr, WorkerPool* workers = nullptr);
    ~BsbReaderCache();
    BsbReaderCache(const BsbReaderCache&) = delete;
    BsbReaderCache& operator=(const BsbReaderCache&) = delete;

    [[nodiscard]] std::optional<BsbWindow> readWindow(const std::filesystem::path& immutableGenerationPanel,
        Bounds bounds, std::uint32_t width, std::uint32_t height, std::stop_token stop = {},
        RasterScaling scaling = RasterScaling::original);
    [[nodiscard]] double minimumProjectedMetresPerPixel(const std::filesystem::path& immutableGenerationPanel,
                                                       std::stop_token stop = {});

    // Release idle readers and avoid retaining reads already in progress.
    void clear();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace chart
