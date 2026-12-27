#pragma once
#include "navigation/geography.hpp"
#include "hydro/prediction.hpp"
#include "hydro/worker.hpp"

namespace chart::navigation {
Water waterAt(const FeatureStore*, std::shared_ptr<const hydro::Scene>, GeoPoint, hydro::Time,
              std::stop_token = {});
ShoreResult coarseShore(GeoPoint position, const Chart& coastline);
}
