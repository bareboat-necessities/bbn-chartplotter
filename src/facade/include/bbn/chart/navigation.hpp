#pragma once
#include "common.hpp"
#include "view.hpp"
#include <vector>
namespace bbn::chart {
namespace detail {
struct Scene;
}
enum class FixQuality { absent, lost, standard, degraded, differential, enhanced };
enum class Orientation { northUp, courseUp, headingUp, manual };
enum class FollowMode { free, boat };
enum class Context { screenCenter, cursor, ownBoat };
struct NavigationState {
    std::optional<GeoPosition> position;
    std::optional<double> speedOverGroundKnots, courseOverGroundTrue, headingTrue, headingMagnetic, magneticVariation,
        horizontalAccuracyMeters;
    FixQuality fix{FixQuality::absent};
    UtcTime timestamp{};
};
struct Vessel {
    std::optional<double> lengthMeters, beamMeters, antennaForwardMeters, antennaStarboardMeters, draftMeters,
        airDraftMeters;
    // Signed vertical distance from the vessel waterline, positive upward.
    std::optional<double> antennaElevationMeters{};
};
struct OwnshipStyle {
    std::uint32_t color{0xffd6691e};
    double sizePixels{24};
    bool accuracy{true}, outline{true};
};
struct NavigationSnapshot {
    NavigationState state;
    Vessel vessel;
    std::optional<GeoPosition> lastKnown;
    bool stale{};
    std::chrono::duration<double> age{};
    Orientation orientation{};
    FollowMode follow{};
};
struct NavigationChanged {};
struct FixChanged {
    FixQuality quality;
    bool stale;
};
struct FixLost {};
struct FixRestored {};
struct OrientationChanged {
    Orientation mode;
};
struct FollowModeChanged {
    FollowMode mode;
};
struct CursorChanged {
    std::optional<GeoPosition> position;
};
struct ContextUpdated {
    Context context;
};
struct ContextInfo;
class Navigation {
public:
    Result<void> update(NavigationState);
    NavigationSnapshot snapshot() const;
    Result<void> clearFix();
    Result<void> setVessel(Vessel);
    Result<void> setOrientation(Orientation);
    Result<void> setFollowMode(FollowMode);
    Result<void> setLookAhead(std::chrono::duration<double>);
    Result<void> setSmoothing(std::chrono::duration<double>);
    Result<void> setFreshness(std::chrono::duration<double>);
    Result<void> centerOnBoat();
    Result<void> setOwnshipStyle(OwnshipStyle);
    Result<void> setPredictor(std::chrono::duration<double>);
    Result<void> setRangeRings(std::vector<double> radiiMetres);
    Result<void> setCursor(std::optional<GeoPosition>);
#ifdef BBN_CHART_QUERIES
    ContextInfo context(Context) const;
#endif
private:
    friend struct detail::Scene;
    explicit Navigation(detail::Scene& s) : scene(s) {}
    detail::Scene& scene;
};
} // namespace bbn::chart
