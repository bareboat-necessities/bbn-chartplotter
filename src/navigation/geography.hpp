#pragma once
#include "charts/navigation_queries.hpp"
#include "navigation/indicators.hpp"
#include <chrono>

namespace chart::navigation {

using Utc = std::chrono::system_clock::time_point;
struct Sample {
    GeoPoint position;
    double metresAway;
    double depth;
    std::string units, datum;
    bool uncertain;
};
struct Depth {
    StoredDatasetMetadata chart;
    std::vector<Sample> soundings;
    std::vector<ChartedValue> areas, hazards;
    std::optional<double> nearbyMinimum;
};
struct Land {
    GeoPoint point;
    double metres;
    std::optional<double> bearingTrue;
    StoredDatasetMetadata source;
    bool inside;
    double nauticalMiles() const { return metres / 1852.; }
};
struct ShoreResult {
    GeoPoint origin{};
    Utc updated{};
    std::optional<Land> land;
    bool incomplete{};
};
struct Geography {
    GeoPoint origin{};
    Utc updated{};
    NavigationCoverageStatus coverage{};
    bool incomplete{};
    std::vector<Depth> charts;
    std::optional<Magnification> zoom(double displayed, const DatasetVersionRef& active) const {
        for (const auto& d : charts)
            if (d.chart.version == active) return magnification(d.chart.metadata.compilationScale, displayed);
        return {};
    }
};

// Synchronous worker functions. Use a background thread with a read-only store.
Geography geography(const FeatureStore&, GeoPoint, double radiusMetres = 250, std::stop_token = {});
ShoreResult nearestLand(const FeatureStore&, GeoPoint, std::stop_token = {});
}
