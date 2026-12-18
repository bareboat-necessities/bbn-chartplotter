#pragma once
#include "navigation/geography.hpp"
#include "hydro/prediction.hpp"
#include "hydro/worker.hpp"

namespace chart::navigation {
enum class Connection { unknown, blocked, clear };
struct Reference {
    const hydro::Series* series{};
    Geodesic fromQuery{};
    Connection connection{};
};
struct Water {
    std::shared_ptr<const hydro::Scene> source;
    hydro::Time evaluated{};
    std::vector<Reference> tides;
    std::optional<Reference> applicable;
    std::optional<hydro::Tide> prediction;
    hydro::Velocity current;
};
Water waterAt(const FeatureStore*, std::shared_ptr<const hydro::Scene>, GeoPoint, hydro::Time,
              std::stop_token = {});
ShoreResult coarseShore(GeoPoint position, const Chart& coastline);
}
