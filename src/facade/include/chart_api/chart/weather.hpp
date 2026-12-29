#pragma once
#include "common.hpp"
#include <filesystem>
#include <memory>
#include <string_view>
#include <vector>

namespace chart_api::chart {
namespace detail {
struct Scene;
}
enum class WeatherField {
    wind,
    gusts,
    pressure,
    waves,
    wavePeriod,
    waveDirection,
    precipitation,
    rainRate,
    temperature,
    seaTemperature,
    currents
};
struct WeatherScale {
    WeatherField field;
    std::string_view name, unit;
    double low, high;
};
const WeatherScale& weatherScale(WeatherField);
// Opaque RGBA in chart overlay byte order, with R in the low byte.
std::uint32_t weatherColor(WeatherField, double value, double brightness = 1);
struct WeatherRun {
    UtcTime reference{};
    std::string center, process, member, model;
    auto operator<=>(const WeatherRun&) const = default;
};
struct WeatherMessage {
    int edition{};
    WeatherRun run;
    UtcTime valid{};
    std::string parameterId, parameter, name, unit, levelType, level, interval, grid, projection;
    int width{}, height{};
    double dx{}, dy{};
    GeoBounds bounds{};
    bool bitmap{}, gridRelative{};
    std::optional<std::size_t> missingCount;
    std::optional<WeatherField> field;
    std::string diagnostic;
};
struct WeatherInventory {
    std::filesystem::path path;
    std::vector<WeatherMessage> messages;
    std::vector<WeatherRun> runs;
};
struct WeatherValue {
    WeatherField field;
    double value;
    std::optional<double> directionTrue; // Wind FROM, current TO. Absent when calm.
};
struct WeatherState {
    std::shared_ptr<const WeatherInventory> inventory;
    WeatherRun run;
    std::vector<WeatherField> fields;
    std::vector<UtcTime> times;
    WeatherField field{};
    UtcTime valid{};
    GeoBounds bounds{};
    double opacity{0.4}, speed{1};
    bool windArrows{true}, isobars{}, loop{}, playing{}, loading{};
    std::string diagnostic; // Last failed request
    std::string warning; // Optional data omitted from this frame
    bool resourceLimited{};
    std::size_t cachedBytes{};
};
struct WeatherChanged {
    enum Kind { loading, loaded, failed, closed, field, time, playback, availability, display } kind;
};

// Owner-thread controls. Opening and frame changes are asynchronous. A snapshot
// always describes the last committed frame, even during replacement.
class Weather {
public:
    ~Weather();
    // Blocking metadata scan. Does not replace an active session.
    static Result<std::shared_ptr<const WeatherInventory>> inspect(const std::filesystem::path&);
    // With a field, use the latest run providing it or report failure.
    Result<void> open(const std::filesystem::path&, std::optional<WeatherField> field = {});
    void cancel();
    void close();
    Result<void> wait() const;
    WeatherState state() const;
    Result<void> setRun(const WeatherRun&);
    Result<void> setField(WeatherField);
    Result<void> setOpacity(double);
    void setWindArrows(bool);
    void setIsobars(bool);
    Result<void> seek(UtcTime); // nearest available time
    void first();
    void previous();
    void next();
    void last();
    void play();
    void pause();
    void stop();
    Result<void> setPlaybackSpeed(double);
    void setLoop(bool);
    // Current frame is memory only. Explicit time may block for decoding.
    std::vector<WeatherValue> sample(GeoPosition) const;
    Result<std::vector<WeatherValue>> sample(GeoPosition, UtcTime) const;

private:
    friend struct detail::Scene;
    friend class Rendering;
    friend class Layers;
    explicit Weather(detail::Scene&);
    struct Impl;
    std::unique_ptr<Impl> impl;
    void shutdown();
    void update();
    void detach();
};
} // namespace chart_api::chart
