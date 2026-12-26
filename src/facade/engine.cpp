#include "scene.hpp"
#include "scheduler/scheduler.hpp"
#include <atomic>
#include <cmath>
#include <thread>

namespace bbn::chart {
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
    return data->state;
}
double Operation::progress() const noexcept {
    return data->progress.load();
}
void Operation::cancel() const noexcept {
    data->stop.request_stop();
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
    std::atomic<EngineState> state{EngineState::created};
    bool dispatching{};
    std::mutex mutex;
    ::chart::Scheduler scheduler{1};
    std::jthread worker;
    std::uint64_t sequence{};
    // Reserve completion capacity until the host consumes the terminal event.
    std::array<std::shared_ptr<Operation::Data>, Events::Bus::capacity> pending;
    explicit Impl(EngineOptions value) : options(std::move(value), events) {}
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
                result = work(token, [weak = std::weak_ptr(op.data)](double p) {
                    if (auto data = weak.lock(); data && std::isfinite(p)) {
                        std::lock_guard lock(data->mutex);
                        if (data->state == OperationState::running)
                            data->progress = std::clamp(p, 0., 1.);
                    }
                });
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
            d.outcome = std::move(result);
            d.state = terminal;
        }
        if (terminal == OperationState::completed)
            events.bus->publish(OperationCompleted{op});
        else if (terminal == OperationState::failed)
            events.bus->publish(OperationFailed{op});
        else
            events.bus->publish(OperationCancelled{op});
    }
};
Engine::Engine(EngineOptions o) : impl(std::make_unique<Impl>(std::move(o))) {
    impl->scene.engine = this;
}
Result<std::unique_ptr<Engine>> Engine::create(EngineOptions o) {
    if (auto valid = Options::validate(o); !valid)
        return valid.error();
    return std::unique_ptr<Engine>(new Engine(std::move(o)));
}
Engine::~Engine() {
    shutdown();
}
Actions& Engine::actions() noexcept {
    return impl->scene.actions;
}
#ifdef BBN_CHART_QUERIES
Queries& Engine::queries() noexcept {
    return impl->scene.queries;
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
    return {true, Events::Bus::capacity};
}
EngineVersion Engine::version() const noexcept {
    return {BBN_ENGINE_VERSION, 1};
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
Result<Operation> Engine::schedule(Work work, bool query) {
    if (!work)
        return Error{ErrorCode::invalidArgument, "Missing operation"};
    auto task = std::make_shared<Work>(std::move(work));
    auto data = std::make_shared<Operation::Data>();
    data->query = query;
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
#ifdef BBN_CHART_QUERIES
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
    events().bus->close();
    for (auto& data : pending)
        if (data)
            data->stop.request_stop();
    impl->scheduler.close();
    if (impl->worker.joinable())
        impl->worker.join();
    impl->scene.close();
    impl->state = EngineState::stopped;
}
} // namespace bbn::chart
