#pragma once
#include "fix.hpp"
#include "navigation.hpp"
#include "prediction.hpp"
#include <functional>

namespace chart {
std::string chartDatumName(std::string_view encoded);
namespace navigation {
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
struct Sample {
    GeoPoint position;
    double metresAway;
    double depth;
    std::string units, datum;
    bool uncertain;
};
// A charted depth in the selected unit. Converted values round toward the
// shallower hundredth. An unknown source unit leaves the value unconverted.
struct DisplayDepth {
    double value;
    std::string units;
};
DisplayDepth displayDepth(double value, std::string_view units, SoundingUnit selected);

} // namespace navigation
} // namespace chart

namespace chart_api::chart {
struct ChartRange {
    std::optional<double> value, upperValue;
    std::string units, datum;
    bool uncertain{};
};
struct ChartDepths {
    std::string cell;
    std::vector<::chart::navigation::Sample> soundings;
    std::vector<ChartRange> areas, hazards;
    std::optional<double> nearbyMinimum;
};
struct LocalDepths {
    bool incomplete{};
    std::vector<ChartDepths> charts;
};
struct ShorePoint {
    GeoPoint point;
    double metres;
    std::optional<double> bearingTrue;
    std::string cell;
    bool inside;
    double nauticalMiles() const { return metres / 1852.; }
};
struct ShoreCheck {
    GeoPoint origin;
    std::chrono::system_clock::time_point updated;
    std::optional<ShorePoint> land;
    bool incomplete;
};
struct LocalConditions {
    std::optional<GeoPoint> position, lastKnown;
    std::optional<Geodesic> fromBoat;
    fixes::Fix fix;
    std::chrono::system_clock::time_point sampled;
    std::shared_ptr<const LocalDepths> details;
    std::optional<ShoreCheck> shore;
    bool unavailable;
    std::shared_ptr<const fixes::Water> water;
};
// Host-thread controls for map panels with their own sampling and redraw cadence.
// Wake callbacks may run on a worker and should only wake the host.
class Environment {
public:
    ~Environment();
    using Wake = std::function<void()>;
    void observeStations(std::filesystem::path cache, bool offline, unsigned days, stations::Provider, Wake);
    void request(GeoPoint center, bool tides, bool currents, bool idle, std::optional<GeoPoint> boat = {});
    std::shared_ptr<const stations::Scene> read() const;
    bool pending() const;
    bool evaluationOnly() const;
#ifdef CHART_API_CHART_QUERIES
    void observeContexts(std::filesystem::path database, Wake);
    void submit(Context, std::optional<GeoPoint>);
    void boat(const fixes::Snapshot&);
    LocalConditions read(Context);
#endif
    void stop() noexcept;

private:
    friend class Engine;
    explicit Environment(detail::Scene&);
    struct Impl;
    std::unique_ptr<Impl> impl;
};
} // namespace chart_api::chart
