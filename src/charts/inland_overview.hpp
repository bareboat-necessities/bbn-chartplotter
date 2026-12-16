/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "charts/cached_coverage.hpp"
#include "charts/chart_viewport.hpp"

#include <map>

class GDALDataset;

namespace chart {

ChartProviderSelection inlandOverviewProviders(const ChartViewport& viewport, ChartProviderSelection enabled);
CoveragePaths inlandWaterways(GDALDataset& dataset, std::stop_token stop = {});

// Owned by the coverage worker. Keep only generalized geographic lines,
// keyed by package revision so panning and new downloads reuse earlier work.
class InlandOverview {
public:
    struct Update {
        std::optional<CoveragePaths> paths;
        bool more{};     // Continue immediately after a time slice.
        bool deferred{}; // Retry later when preparation memory is available.
    };

    Update refresh(const std::filesystem::path& cache, ChartProviderSelection providers, const ChartQuilt* quilt,
                   bool force, std::stop_token stop, const ResourceManager* resources);

private:
    struct Package {
        std::filesystem::file_time_type modified;
        std::uintmax_t bytes;
        std::map<std::string, CoveragePaths> cells;
        bool complete{};
        std::size_t geometryBytes{};
    };
    std::map<std::filesystem::path, Package> packages_;
};

} // namespace chart
