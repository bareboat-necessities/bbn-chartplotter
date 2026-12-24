#pragma once
#include "charts/navigation_queries.hpp"
#include "navigation/indicators.hpp"
#include <chrono>
#include <array>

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

// A charted depth in the selected unit. Converted values round toward the
// shallower hundredth. An unknown source unit leaves the value unconverted.
struct DisplayDepth {
    double value;
    std::string units;
};
DisplayDepth displayDepth(double value, std::string_view units, SoundingUnit selected);

// Synchronous worker functions. Use a background thread with a read-only store.
Geography geography(const FeatureStore&, GeoPoint, double radiusMetres = 250, std::stop_token = {});
ShoreResult nearestLand(const FeatureStore&, GeoPoint, std::stop_token = {});

// Worker-local cache for exact positions. Entries retain their original times.
// The supplied store must outlive this object.
class GeographicCache {
public:
    explicit GeographicCache(const FeatureStore& store) : store_(store) {}
    std::shared_ptr<const Geography> depth(GeoPoint p, std::stop_token stop = {}) {
        return lookup(depths_, p, stop, [&]{ return geography(store_,p,250,stop); });
    }
    std::shared_ptr<const ShoreResult> shore(GeoPoint p, std::stop_token stop = {}) {
        return lookup(shores_, p, stop, [&]{ return nearestLand(store_,p,stop); });
    }
private:
    template<class T> struct Entry {
        std::shared_ptr<const T> value;
        FeatureStore::Revision revision{};
        std::chrono::steady_clock::time_point expires{};
    };
    template<class T, class Load>
    std::shared_ptr<const T> lookup(std::array<Entry<T>, 4>& entries, GeoPoint p,
                                    std::stop_token stop, Load load) {
        const auto rev = store_.revision();
        const auto now = std::chrono::steady_clock::now();
        auto* oldest = &entries.front();
        for (auto& e : entries) {
            if (e.value && e.value->origin == p && e.revision == rev && now < e.expires)
                return e.value;
            if (e.expires < oldest->expires) oldest = &e;
        }
        auto value = std::make_shared<T>(load());
        if (!stop.stop_requested() && store_.revision() == rev)
            *oldest = {value, rev, now+std::chrono::minutes(2)};
        return value;
    }
    const FeatureStore& store_;
    std::array<Entry<Geography>,4> depths_{};
    std::array<Entry<ShoreResult>,4> shores_{};
};
}
