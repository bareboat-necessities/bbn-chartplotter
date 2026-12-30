#pragma once
#include "events.hpp"
#include "navigation.hpp"
#include "operation.hpp"
#include "options.hpp"
#include "overlays.hpp"
#ifdef CHART_API_CHART_QUERIES
#include "routing.hpp"
#endif
#include "rendering.hpp"
#ifndef CHART_API_CHART_CAMERA_ONLY
#include "storage.hpp"
#include "environment.hpp"
#include "weather.hpp"
#include "radar.hpp"
#endif

namespace chart_api::chart {
namespace detail {
struct StorageJob;
}
enum class EngineState { created, running, stopping, stopped };
struct EngineStarted {};
struct Capabilities {
    bool dataOnly;
    unsigned pendingOperations;
    // Services compiled into the engine, independent of loaded data or attached surfaces.
    bool storage{}, environment{}, weather{}, queries{}, routing{}, radar{};
};
struct EngineVersion {
    unsigned major, minor, patch, api;
};
class Engine {
public:
    static Result<std::unique_ptr<Engine>> create(EngineOptions options = {});
    ~Engine();
    Engine(const Engine&) = delete;
    Engine& operator=(const Engine&) = delete;
    Actions& actions() noexcept;
    Rendering& rendering() noexcept;
#ifdef CHART_API_CHART_QUERIES
    Queries& queries() noexcept;
    Routing& routing() noexcept;
#endif
#ifndef CHART_API_CHART_CAMERA_ONLY
    Radar& radar() noexcept;
    Weather& weather() noexcept;
    Environment& environment() noexcept;
    Storage& storage() noexcept;
#endif
    Navigation& navigation() noexcept;
    Overlays& overlays() noexcept;
    Layers& layers() noexcept;
    Events& events() noexcept;
    Options& options() noexcept;
    Result<void> start();
    Result<Operation> submit(Work);
    void processEvents();
    void shutdown() noexcept;
    EngineState state() const noexcept;
    Capabilities capabilities() const noexcept;
    EngineVersion version() const noexcept;

private:
    friend class Queries;
    friend class Storage;
    Result<Operation> schedule(Work, bool query, std::shared_ptr<detail::StorageJob> job = {});
    explicit Engine(EngineOptions);
    struct Impl;
    std::unique_ptr<Impl> impl;
};
} // namespace chart_api::chart
