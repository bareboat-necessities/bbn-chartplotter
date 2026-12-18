#pragma once
#include "navigation/water.hpp"
#include "navigation/state.hpp"
#include <array>
#include <condition_variable>
#include <functional>
#include <thread>

namespace chart::navigation {
enum class Context { center, cursor, boat };

struct ContextResult {
    std::optional<GeoPoint> position;
    std::optional<GeoPoint> lastKnown;
    std::optional<Geodesic> fromBoat;
    Fix fix{Fix::absent};
    Utc sampled{};
    std::shared_ptr<const Geography> details;
    std::shared_ptr<const ShoreResult> shore;
    bool unavailable{};
    std::shared_ptr<const Water> water;
};

// One pending position per context. The shoreline clock belongs to the
// context, so pointer motion cannot bypass the two-minute interval.
class Contexts {
public:
    Contexts(std::filesystem::path database, std::function<void()> wake);
    ~Contexts();
    void submit(Context, std::optional<GeoPoint>);
    void boat(const Snapshot&, Clock::time_point now = Clock::now());
    void stations(std::shared_ptr<const hydro::Scene> scene);
    ContextResult read(Context) const;

private:
    struct Slot {
        ContextResult result{};
        Clock::time_point nextShore{}, nextQuery{};
        bool pending{};
        std::stop_source obsolete{std::nostopstate};
    };
    void setPosition(Slot&, std::optional<GeoPoint>);
    void run(std::stop_token);
    std::filesystem::path database_;
    std::function<void()> wake_;
    mutable std::mutex mutex_;
    std::condition_variable_any ready_;
    std::array<Slot, 3> slots_{};
    std::shared_ptr<const hydro::Scene> stations_;
    Clock::time_point refresh_{};
    std::jthread worker_;
};
}
