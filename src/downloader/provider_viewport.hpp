/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "downloader/chart_provider.hpp"

namespace chart {

// Owned by the viewport loader thread. The catalogue is immutable between
// refreshes. Keep the same traversal order and borrow its cells by band.
class ProviderViewportIndex {
public:
    void append(std::vector<ChartInventoryCell>& cells, const std::shared_ptr<const ProviderCatalogue>& catalogue,
                const std::filesystem::path& cache, const ChartViewport& viewport,
                ChartProviderSelection providers = {});

private:
    std::weak_ptr<const ProviderCatalogue> indexed_;
    std::array<std::vector<const ProviderCell*>, 6> bands_;
};

} // namespace chart
