#include "scene.hpp"
#include "scheduler/scheduler.hpp"
#include "storage_job.hpp"
#ifndef CHART_API_CHART_CAMERA_ONLY
#include "charts/charts.hpp"
#include "charts/pack_roots.hpp"
#endif
#include <atomic>
#include <cmath>
#include <thread>

namespace chart_api::chart {
Events::Events() : bus(std::make_shared<Bus>()) {
}
Subscription Events::connect(std::type_index type, std::function<void(const void*)> fn) {
    auto slot = std::make_shared<Bus::Slot>(type, std::move(fn));
    std::lock_guard lock(bus->mutex);
    if (bus->closed)
        return {};
    // Registration pays for the snapshot. Dispatch never allocates or copies callbacks.
    auto next = std::make_shared<Bus::Slots>();
    next->reserve(bus->slots->size() + 1);
    for (const auto& weak : *bus->slots)
        if (!weak.expired())
            next->push_back(weak);
    next->emplace_back(slot);
    bus->slots = std::move(next);
    return Subscription(std::move(slot));
}
void Events::setWakeupCallback(std::function<void()> callback) {
    Bus::Wake next;
    if (callback)
        next = std::make_shared<std::function<void()>>(std::move(callback));
    std::lock_guard lock(bus->mutex);
    if (!bus->closed)
        bus->wake.swap(next);
}

struct Operation::Data {
    OperationId id{};
    bool query{};
    std::shared_ptr<detail::StorageJob> job;
    std::stop_source attempt{std::nostopstate};
    std::condition_variable_any resumed;
    bool paused{};
    std::mutex mutex;
    OperationState state{OperationState::queued};
    std::atomic<double> progress{};
    std::stop_source stop;
    Result<void> outcome{Error{ErrorCode::invalidState, "Operation pending"}};
};
OperationId Operation::id() const noexcept {
    return data->id;
}
OperationState Operation::state() const {
    std::lock_guard lock(data->mutex);
    return data->paused ? OperationState::paused : data->state;
}
double Operation::progress() const noexcept {
    return data->progress.load();
}
void Operation::cancel() const noexcept {
    data->stop.request_stop();
}
OperationCapabilities Operation::capabilities() const noexcept {
    bool can = data->job && data->job->resumable;
    return {true, can, can};
}
Result<void> Operation::pause() const {
    if (!capabilities().pause)
        return Error{ErrorCode::unsupported, "Cannot pause this operation"};
    std::stop_source attempt(std::nostopstate);
    {
        std::lock_guard lock(data->mutex);
        if (data->stop.stop_requested() ||
            (data->state != OperationState::queued && data->state != OperationState::running))
            return Error{ErrorCode::invalidState, "Operation ended"};
        data->paused = true;
        attempt = data->attempt;
    }
    attempt.request_stop();
    return {};
}
Result<void> Operation::resume() const {
    if (!capabilities().resume)
        return Error{ErrorCode::unsupported, "Cannot resume this operation"};
    {
        std::lock_guard lock(data->mutex);
        if (!data->paused || data->stop.stop_requested())
            return Error{ErrorCode::invalidState, "Operation is not paused"};
        data->paused = false;
    }
    data->resumed.notify_all();
    return {};
}
Result<void> Operation::wait() const {
    std::unique_lock lock(data->mutex);
    data->resumed.wait(lock, [&] {
        return data->state == OperationState::completed || data->state == OperationState::failed ||
               data->state == OperationState::cancelled;
    });
    return data->outcome;
}
Result<void> Operation::result() const {
    std::lock_guard lock(data->mutex);
    return data->outcome;
}

namespace {

Error wrongState() {
    return {ErrorCode::invalidState, "Engine is not running"};
}
} // namespace
struct Engine::Impl {
    const std::thread::id owner = std::this_thread::get_id();
    Events events;
    Options options;
    detail::Scene scene{events, options};
#ifndef CHART_API_CHART_CAMERA_ONLY
#ifdef CHART_API_CHART_QUERIES
    Routing routing;
#endif
    Storage storage;
    Environment environment{scene};
#endif
    std::atomic<EngineState> state{EngineState::created};
    bool dispatching{};
    std::mutex mutex;
    ::chart::Scheduler scheduler{1};
    std::jthread worker;
    std::uint64_t sequence{};
    // Reserve completion capacity until the host consumes the terminal event.
    std::array<std::shared_ptr<Operation::Data>, Events::Bus::capacity> pending;
    explicit Impl(EngineOptions value, [[maybe_unused]] Engine& owner)
        : options(std::move(value), events)
#ifndef CHART_API_CHART_CAMERA_ONLY
          ,
#ifdef CHART_API_CHART_QUERIES
          routing(owner),
#endif
          storage(owner, scene)
#endif
    {
    }
    void execute(Operation op, Work& work) {
        auto& d = *op.data;
        auto token = d.stop.get_token();
        Result<void> result;
        if (state == EngineState::running && !token.stop_requested()) {
            {
                std::lock_guard lock(d.mutex);
                d.state = OperationState::running;
            }
            try {
                auto progress = [weak = std::weak_ptr(op.data), bus = std::weak_ptr(events.bus)](double p) {
                    if (auto data = weak.lock(); data && std::isfinite(p)) {
                        p = std::clamp(p, 0., 1.);
                        {
                            std::lock_guard lock(data->mutex);
                            if (data->state != OperationState::running)
                                return;
                            data->progress = p;
                        }
#ifndef CHART_API_CHART_CAMERA_ONLY
                        if (auto queue = bus.lock(); queue && data->job) {
                            if (data->job->download)
                                queue->publish(DownloadProgress{data->id, p});
                            else if (data->job->preparation)
                                queue->publish(PreparationProgress{data->id, p});
                        }
#endif
                    }
                };
#ifndef CHART_API_CHART_CAMERA_ONLY
                if (d.job && d.job->download)
                    events.bus->publish(DownloadStarted{d.id});
#endif
                if (!op.capabilities().pause)
                    result = work(token, progress);
                else
                    for (;;) {
                        std::stop_source attempt;
                        {
                            std::unique_lock lock(d.mutex);
                            d.resumed.wait(lock, token, [&] { return !d.paused; });
                            if (token.stop_requested()) {
                                result = Error{ErrorCode::cancelled, "Cancelled"};
                                break;
                            }
                            d.attempt = attempt;
                        }
                        std::stop_callback cancel(token, [attempt]() mutable { attempt.request_stop(); });
                        result = work(attempt.get_token(), progress);
                        // Resumable transfers retain verified volumes on disk. A
                        // completed commit wins a race with a late pause request.
                        if (result || token.stop_requested() || !attempt.stop_requested())
                            break;
                    }
            } catch (const std::exception& e) {
                result = Error{ErrorCode::internal, e.what()};
            } catch (...) {
                result = Error{ErrorCode::internal, "Unhandled task exception"};
            }
        } else
            result = Error{ErrorCode::cancelled, "Cancelled before execution"};
        OperationState terminal;
        {
            std::lock_guard lock(d.mutex);
            if (result) {
                terminal = OperationState::completed;
                d.progress = 1;
            } else
                terminal =
                    result.error().code == ErrorCode::cancelled ? OperationState::cancelled : OperationState::failed;
            d.paused = false;
            d.outcome = std::move(result);
            d.state = terminal;
        }
        d.resumed.notify_all();
        if (terminal == OperationState::completed)
            events.bus->publish(OperationCompleted{op});
        else if (terminal == OperationState::failed)
            events.bus->publish(OperationFailed{op});
        else
            events.bus->publish(OperationCancelled{op});
    }
};
Engine::Engine(EngineOptions o) : impl(std::make_unique<Impl>(std::move(o), *this)) {
    impl->scene.engine = this;
}
Result<std::unique_ptr<Engine>> Engine::create(EngineOptions o) {
    if (auto valid = Options::validate(o); !valid)
        return valid.error();
    try {
        auto engine = std::unique_ptr<Engine>(new Engine(std::move(o)));
#ifndef CHART_API_CHART_CAMERA_ONLY
        auto& scene = engine->impl->scene;
        ::chart::PackScope scope(scene.mounts);
        const auto& dirs = scene.settings.storage;
        auto root = dirs.packDirectory;
        if (root.empty())
            root = (dirs.cacheDirectory.empty() ? ::chart::defaultCacheDirectory() : dirs.cacheDirectory) / "packs";
        ::chart::setPackRoot(root);
#endif
        return engine;
    } catch (const std::exception& ex) {
        return Error{ErrorCode::storage, ex.what()};
    }
}
Engine::~Engine() {
    shutdown();
}
Actions& Engine::actions() noexcept {
    return impl->scene.actions;
}
#ifdef CHART_API_CHART_QUERIES
Routing& Engine::routing() noexcept { return impl->routing; }
Queries& Engine::queries() noexcept {
    return impl->scene.queries;
}
#endif
#ifndef CHART_API_CHART_CAMERA_ONLY
Radar& Engine::radar() noexcept { return impl->scene.radar; }
Weather& Engine::weather() noexcept { return impl->scene.weather; }
Environment& Engine::environment() noexcept {return impl->environment;}
Storage& Engine::storage() noexcept {
    return impl->storage;
}
#endif
Navigation& Engine::navigation() noexcept {
    return impl->scene.navigation;
}
Overlays& Engine::overlays() noexcept {
    return impl->scene.overlays;
}
Layers& Engine::layers() noexcept {
    return impl->scene.layers;
}
Rendering& Engine::rendering() noexcept {
    return impl->scene.rendering;
}
Events& Engine::events() noexcept {
    return impl->events;
}
Options& Engine::options() noexcept {
    return impl->options;
}
EngineState Engine::state() const noexcept {
    return impl->state;
}
Capabilities Engine::capabilities() const noexcept {
    Capabilities capabilities{true, Events::Bus::capacity};
#ifndef CHART_API_CHART_CAMERA_ONLY
    capabilities.storage = capabilities.environment = capabilities.weather = capabilities.radar = true;
#endif
#ifdef CHART_API_CHART_QUERIES
    capabilities.queries = capabilities.routing = true;
#endif
    return capabilities;
}
EngineVersion Engine::version() const noexcept {
    return {CHART_API_ENGINE_VERSION, 1};
}
Result<void> Engine::start() {
    if (std::this_thread::get_id() != impl->owner || state() != EngineState::created)
        return Error{ErrorCode::invalidState, "Start once on the owner thread"};
    impl->scene.running = true;
    impl->state = EngineState::running;
    events().bus->publish(EngineStarted{});
    return {};
}
Result<Operation> Engine::submit(Work work) {
    return schedule(std::move(work), false);
}
Result<Operation> Engine::schedule(Work work, bool query, std::shared_ptr<detail::StorageJob> job) {
    if (!work)
        return Error{ErrorCode::invalidArgument, "Missing operation"};
    auto task = std::make_shared<Work>(std::move(work));
    auto data = std::make_shared<Operation::Data>();
    data->query = query;
    data->job = std::move(job);
    std::lock_guard lock(impl->mutex);
    if (state() != EngineState::running)
        return wrongState();
    auto slot = std::ranges::find(impl->pending, nullptr);
    Error full{ErrorCode::resourceLimit, "Operation queue full, drain events"};
    if (slot == impl->pending.end())
        return full;
    data->id = OperationId(++impl->sequence);
    Operation op(data);
    try {
        if (!impl->worker.joinable())
            impl->worker = std::jthread([p = impl.get()](std::stop_token token) { p->scheduler.work(token); });
        if (!impl->scheduler.tryPost(::chart::Priority::visibleChart,
                                     [p = impl.get(), op, task] { p->execute(op, *task); }))
            return full;
    } catch (const std::exception& e) {
        return Error{ErrorCode::resourceLimit, e.what()};
    }
    *slot = data;
    return op;
}
void Engine::processEvents() {
    if (std::this_thread::get_id() != impl->owner || impl->dispatching || state() != EngineState::running)
        return;
    auto bus = events().bus;
    auto& batch = bus->dispatch;
    {
        std::lock_guard lock(bus->mutex);
        if (bus->queue.empty())
            return;
        batch.swap(bus->queue);
    }
    impl->dispatching = true;
    struct Reset {
        bool& flag;
        ~Reset() { flag = false; }
    } reset{impl->dispatching};
    for (auto& item : batch) {
        if (state() != EngineState::running)
            break;
        std::visit(
            [&](const auto& event) {
                if constexpr (requires { event.operation; }) {
                    std::lock_guard lock(impl->mutex);
                    for (auto& slot : impl->pending)
                        if (slot == event.operation.data) {
                            slot.reset();
                            break;
                        }
                }
                auto slots = [&] {
                    std::lock_guard lock(bus->mutex);
                    return bus->slots;
                }();
                auto deliver = [&](const auto& value) {
                    for (auto& weak : *slots) {
                        if (state() != EngineState::running)
                            break;
                        if (auto slot = weak.lock(); slot && slot->type == typeid(value)) {
                            try {
                                slot->invoke(&value);
                            } catch (...) {
                            }
                        }
                    }
                };
                deliver(event);
#ifndef CHART_API_CHART_CAMERA_ONLY
                if constexpr (requires { event.operation; }) {
                    auto op = event.operation;
                    if (auto job = op.data->job) {
                        if (job->download) {
                            if (op.state() == OperationState::completed)
                                deliver(DownloadCompleted{op});
                            else
                                deliver(DownloadFailed{op});
                        }
                        if (op.state() == OperationState::completed) {
                            if (job->preparation)
                                deliver(PreparationCompleted{op});
                            if (auto& report = job->report) {
                                for (auto& id : report->activated)
                                    deliver(PackInstalled{op, id});
                                for (auto& id : report->removed)
                                    deliver(PackRemoved{op, id});
                                if (job->action == PackAction::check)
                                    for (auto& p : report->packs)
                                        if (packUpdate(p))
                                            deliver(PackUpdateAvailable{op, p.id});
                                if (job->action == PackAction::verify)
                                    deliver(PackVerificationCompleted{op});
                            }
                            if (!job->preview)
                                deliver(CacheChanged{op});
                        }
                    }
                }
#endif
#ifdef CHART_API_CHART_QUERIES
                // Derive domain callbacks from the reserved terminal event.
                if constexpr (requires { event.operation; }) {
                    if (event.operation.data->query) {
                        if (event.operation.state() == OperationState::completed)
                            deliver(QueryCompleted{event.operation});
                        else
                            deliver(QueryFailed{event.operation});
                    }
                }
#endif
            },
            item);
    }
    batch.clear();
}
void Engine::shutdown() noexcept {
    decltype(impl->pending) pending;
    {
        std::lock_guard lock(impl->mutex);
        if (state() == EngineState::stopped || state() == EngineState::stopping)
            return;
        impl->state = EngineState::stopping;
        pending.swap(impl->pending);
    }
#ifdef CHART_API_CHART_QUERIES
    impl->routing.shutdownTracker();
#endif
#ifndef CHART_API_CHART_CAMERA_ONLY
    impl->scene.radar.shutdown();
#endif
    events().bus->close();
    for (auto& data : pending)
        if (data)
            data->stop.request_stop();
    impl->scheduler.close();
    if (impl->worker.joinable())
        impl->worker.join();
#ifndef CHART_API_CHART_CAMERA_ONLY
    impl->environment.stop();
#endif
    impl->scene.close();
    impl->state = EngineState::stopped;
}
} // namespace chart_api::chart
