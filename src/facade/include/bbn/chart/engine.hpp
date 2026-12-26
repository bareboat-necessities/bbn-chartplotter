#pragma once
#include "events.hpp"
#include "navigation.hpp"
#include "operation.hpp"
#include "options.hpp"
#include "overlays.hpp"
#ifdef BBN_CHART_QUERIES
#include "queries.hpp"
#endif
#include "rendering.hpp"

namespace bbn::chart {
enum class EngineState { created, running, stopping, stopped };
struct EngineStarted {};
struct Capabilities {
    bool dataOnly;
    unsigned pendingOperations;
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
#ifdef BBN_CHART_QUERIES
    Queries& queries() noexcept;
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
    Result<Operation> schedule(Work, bool query);
    explicit Engine(EngineOptions);
    struct Impl;
    std::unique_ptr<Impl> impl;
};
} // namespace bbn::chart
