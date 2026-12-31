#pragma once
#include "common.hpp"
#include <memory>
#include <vector>

namespace chart_api::chart {
namespace detail {
struct Scene;
struct RadarAccess;
} // namespace detail
using RadarTime = std::chrono::steady_clock::time_point;

enum class EchoKind { empty, intensity, approaching, receding, history, targetBorder };
struct RadarColor {
    EchoKind kind{};
    std::uint8_t red{}, green{}, blue{}, alpha{};
};
struct RadarSource {
    std::string id;
    std::uint64_t generation{};
    unsigned slots{}, maxSamples{};
    bool sparse{}, replay{};
    std::vector<RadarColor> legend;
};
struct RadarSpoke {
    unsigned angle{};
    std::optional<unsigned> bearing;
    double rangeMeters{};
    std::vector<std::uint8_t> samples; // First bin at zero, last at rangeMeters.
    std::optional<std::int64_t> unixMillis;
    std::uint64_t sequence{}; // Positive capture order, assigned before asynchronous work.
    RadarTime received{}, deadline{};
    std::optional<GeoPosition> antenna;
    bool derivedBearing{}, derivedAntenna{};
};
struct RadarBatch {
    std::string id;
    std::uint64_t generation{};
    std::vector<RadarSpoke> spokes;
};
enum class RadarPalette { day, dusk, night };
struct RadarStyle {
    bool visible{true};
    float opacity{0.7f};
    RadarPalette palette{};
    int order{};
    bool operator==(const RadarStyle &) const = default;
};
struct RadarStatus {
    std::uint64_t generation{}, rejected{}, dropped{}, gaps{}, expired{}, uploadedBytes{}, uploadedRows{};
    std::size_t retainedBytes{}, rows{};
    std::optional<RadarTime> lastReceipt, lastSweep;
    std::optional<std::chrono::milliseconds> age;
    bool active{}, attached{}, limited{};
    std::string reason;
};
struct RadarChanged {}; // Coalesced. Read status for each source.

#ifndef CHART_API_CHART_CAMERA_ONLY
class Radar {
public:
    static constexpr unsigned version = 1, maxSources = 2, maxSlots = 8192, maxSamples = 4096, maxBatch = 512,
                              maxSourceBytes = 8 * 1024 * 1024;
    ~Radar();
    Result<void> configure(const RadarSource &, RadarStyle = {});
    // Producer safe. Invalid batches never partially replace retained rows.
    Result<void> submit(const RadarBatch &);
    Result<void> style(const std::string &, RadarStyle);
    void invalidate(const std::string &, std::uint64_t generation, std::string reason);
    void clear(const std::string &id, std::uint64_t generation) { invalidate(id, generation, {}); }
    void release(const std::string &);
    RadarStatus status(const std::string &) const;

private:
    friend struct detail::Scene;
    friend struct detail::RadarAccess;
    friend class Rendering;
    friend class Engine;
    explicit Radar(detail::Scene &);
    void shutdown();
    std::optional<RadarTime> deadline() const;
    bool pending() const;
    struct Impl;
    std::unique_ptr<Impl> impl;
};
#endif
} // namespace chart_api::chart
