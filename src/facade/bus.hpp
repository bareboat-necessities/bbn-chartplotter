#pragma once
#include <algorithm>
#include <chart_api/chart/engine.hpp>
#include <condition_variable>
#include <mutex>
#include <vector>

namespace chart_api::chart {
struct Events::Bus {
    struct Slot {
        std::type_index type;
        std::function<void(const void*)> invoke;
    };
    using Wake = std::shared_ptr<std::function<void()>>;
    using Event =
        std::variant<EngineStarted, OptionsChanged, OperationCompleted, OperationCancelled, OperationFailed,
                     ViewChanged, ViewSettled, FramePresented, RedrawRequested, RenderingLimited, DeviceLost,
                     ChartLoading, ChartReady, ChartFailed, ChartStackChanged, ActiveChartsChanged, ChartSelected,
                     LayerChanged, OverzoomChanged, CoverageChanged, DepthAvailabilityChanged, PortrayalChanged,
                     OverlayChanged, OverlayUnavailable, OverlayPicked, NavigationChanged, FixChanged, FixLost,
                     FixRestored, OrientationChanged, FollowModeChanged, CursorChanged, ContextUpdated
#ifndef CHART_API_CHART_CAMERA_ONLY
                     ,
                     RadarChanged, WeatherChanged, DownloadStarted, DownloadProgress, PreparationProgress
#endif
#ifdef CHART_API_CHART_QUERIES
                     ,
                     FeaturePicked, RouteValidityChanged, RouteNavigationEvent
#endif
                     >;
    std::mutex mutex;
    std::condition_variable idle;
    // Terminal notifications have reserved slots even if chart activity is high.
    // Keep a separate bounded set of per-chart notifications between host ticks.
    static constexpr unsigned capacity = 128;
    static constexpr unsigned chartCapacity = 256;
    static constexpr size_t storage =
        4 * capacity + std::variant_size_v<Event> + chartCapacity + unsigned(Layer::count) + 3
#ifndef CHART_API_CHART_CAMERA_ONLY
        + WeatherChanged::display
#endif
        ;
    using Slots = std::vector<std::weak_ptr<Slot>>;
    std::shared_ptr<const Slots> slots = std::make_shared<Slots>();
    std::vector<Event> queue, dispatch;
    Bus() {
        static_assert(std::is_nothrow_move_constructible_v<Event>);
        queue.reserve(storage);
        dispatch.reserve(storage);
    }
    Wake wake;
    unsigned waking{};
    bool closed{};
    std::uint64_t latestRevision{};

    void publish(Event event) {
        Wake notify;
        {
            std::lock_guard lock(mutex);
            if (closed)
                return;
            if (auto change = std::get_if<OptionsChanged>(&event)) {
                if (change->revision <= latestRevision)
                    return;
                latestRevision = change->revision;
                for (auto& item : queue)
                    if (auto pending = std::get_if<OptionsChanged>(&item)) {
                        pending->revision = std::max(pending->revision, change->revision);
                        return;
                    }
            }
#ifdef CHART_API_CHART_QUERIES
            // Reserve a FIFO for transitions independent of chart notifications.
            if (std::holds_alternative<RouteNavigationEvent>(event)) {
                const auto transition = [](const Event& e) { return std::holds_alternative<RouteNavigationEvent>(e); };
                if (queue.size() >= capacity && std::count_if(queue.begin(), queue.end(), transition) >= capacity) {
                    auto next = queue.erase(std::find_if(queue.begin(), queue.end(), transition));
                    std::get<RouteNavigationEvent>(*std::find_if(next, queue.end(), transition)).historyLost = true;
                }
            } else
#endif
            if (!std::holds_alternative<OperationCompleted>(event) &&
                !std::holds_alternative<OperationCancelled>(event) && !std::holds_alternative<OperationFailed>(event)) {
                const auto chartId = [](const Event& e) -> const std::string* {
                    if (auto ready = std::get_if<ChartReady>(&e))
                        return &ready->chartId;
                    if (auto failed = std::get_if<ChartFailed>(&e))
                        return &failed->chartId;
                    return nullptr;
                };
                unsigned charts{};
                const auto* id = chartId(event);
                for (auto& current : queue) {
                    if (id && chartId(current))
                        ++charts;
                    if (current.index() != event.index())
                        continue;
                    if (id && *chartId(current) != *id)
                        continue;
#ifndef CHART_API_CHART_CAMERA_ONLY
                    if (auto weather = std::get_if<WeatherChanged>(&event);
                        weather && std::get<WeatherChanged>(current).kind != weather->kind)
                        continue;
                    if (auto dl = std::get_if<DownloadStarted>(&event);
                        dl && std::get<DownloadStarted>(current).id != dl->id)
                        continue;
                    if (auto dl = std::get_if<DownloadProgress>(&event);
                        dl && std::get<DownloadProgress>(current).id != dl->id)
                        continue;
                    if (auto prep = std::get_if<PreparationProgress>(&event);
                        prep && std::get<PreparationProgress>(current).id != prep->id)
                        continue;
#endif
                    if (auto layer = std::get_if<LayerChanged>(&event);
                        layer && std::get<LayerChanged>(current).layer != layer->layer)
                        continue;
                    if (auto context = std::get_if<ContextUpdated>(&event);
                        context && std::get<ContextUpdated>(current).context != context->context)
                        continue;
                    current = std::move(event);
                    return;
                }
                if (id && charts >= chartCapacity) {
                    // Tell hosts to refresh from chartStack on overflow.
                    for (auto& current : queue)
                        if (std::holds_alternative<RenderingLimited>(current))
                            return;
                    event = RenderingLimited{"Chart notification limit reached, refresh chart stack"};
                }
            }
            queue.push_back(std::move(event));
            if (queue.size() == 1 && wake) {
                notify = wake;
                ++waking;
            }
        }
        if (notify) {
            try {
                (*notify)();
            } catch (...) {
            }
            std::lock_guard lock(mutex);
            if (!--waking)
                idle.notify_all();
        }
    }
    void close() {
        Wake old;
        std::unique_lock lock(mutex);
        closed = true;
        old = std::move(wake);
        queue.clear();
        slots.reset();
        idle.wait(lock, [&] { return !waking; });
    }
};
} // namespace chart_api::chart
