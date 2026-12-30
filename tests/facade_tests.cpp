#include <atomic>
#include <chart_api/chart/chartplotter.hpp>
#include <future>
#include <iostream>
#include <set>
#include <stdexcept>
#include <thread>
using namespace chart_api::chart;
#define CHECK(x)                                                                                                       \
    do {                                                                                                               \
        if (!(x))                                                                                                      \
            throw std::runtime_error(#x);                                                                              \
    } while (false)
static_assert(!std::is_copy_constructible_v<Subscription>);
static_assert(!std::is_copy_constructible_v<Engine>);
void transactions() {
    auto engine = Engine::create().value();
    const auto capabilities = engine->capabilities();
#ifdef CHART_API_CHART_CAMERA_ONLY
    CHECK(!capabilities.storage && !capabilities.environment && !capabilities.weather);
#else
    CHECK(capabilities.storage && capabilities.environment && capabilities.weather);
#endif
#ifdef CHART_API_CHART_QUERIES
    CHECK(capabilities.queries && capabilities.routing);
#else
    CHECK(!capabilities.queries && !capabilities.routing);
#endif
    auto& options = engine->options();
    auto o = options.snapshot();
    CHECK(o.portrayal.depthShades == DepthShades::four);
    CHECK(o.storage.defaultFeatureShards == 4);
    CHECK(o.display.width == 1280 && o.network.downloadJobs == 4);
    std::set<std::string> ids;
    for (auto& d : options.descriptors()) {
        CHECK(ids.insert(d.id).second);
        CHECK(d.defaultValue == d.currentValue);
    }
    CHECK(ids.contains("storage.navigationDatabase"));
    auto storage = o.storage;
    storage.navigationDatabase = "boat.sqlite";
    auto changed = options.set(&EngineOptions::storage, storage).value();
    CHECK(changed.size() == 1 && changed.front().id == "storage.navigationDatabase" &&
          changed.front().impact == Impact::restartRequired);
    CHECK(options.snapshot().storage.navigationDatabase == storage.navigationDatabase);
    CHECK(options.reset().value().size() == 1);
    o.display.samples = 3;
    o.network.packsOnly = true;
    CHECK(!options.apply(o));
    CHECK(!Engine::create(o));
    CHECK(!options.snapshot().network.packsOnly);
    o.display.samples = 4;
    CHECK(options.preview(o).value().size() == 2);
    CHECK(!options.snapshot().network.packsOnly);
    CHECK(options.apply(o).value().size() == 2);
    CHECK(options.snapshot().network.chartsOffline());
    CHECK(!options.snapshot().network.offline);
    CHECK(options.apply(o).value().empty());
    o.network.refresh = true;
    CHECK(!options.apply(o));
    CHECK(options.reset().value().size() == 2);
    o = options.defaults();
    o.display.tilt = std::numeric_limits<double>::quiet_NaN();
    CHECK(!options.preview(o));
}
void callbacks() {
    Subscription survivor;
    auto engine = Engine::create().value();
    auto other = Engine::create().value();
    CHECK(other->start());
    CHECK(engine->state() == EngineState::created);
    std::vector<int> order;
    Subscription later;
    auto first = engine->events().subscribe<EngineStarted>([&](auto&) {
        order.push_back(1);
        later.disconnect();
        auto opts = engine->options().snapshot();
        opts.display.width = 640;
        (void)engine->options().apply(opts);
        engine->processEvents();
        throw std::runtime_error("callback");
    });
    later = engine->events().subscribe<EngineStarted>([&](auto&) { order.push_back(2); });
    survivor = engine->events().subscribe<EngineStarted>([&](auto&) { order.push_back(3); });
    std::uint64_t revision{};
    auto changed = engine->events().subscribe<OptionsChanged>([&](auto& e) { revision = e.revision; });
    std::atomic_int wakeups{};
    engine->events().setWakeupCallback([&] { ++wakeups; });
    CHECK(engine->start());
    CHECK(!engine->start());
    std::jthread([&] { engine->processEvents(); }).join();
    CHECK(order.empty() && wakeups == 1);
    engine->processEvents();
    CHECK((order == std::vector<int>{1, 3}));
    CHECK(revision == 0 && wakeups == 2);
    std::vector<std::jthread> producers;
    for (int i = 0; i < 4; ++i)
        producers.emplace_back([&, i] {
            for (int j = 0; j < 25; ++j) {
                auto display = engine->options().get(&EngineOptions::display);
                display.width = 800 + i * 25 + j;
                CHECK(engine->options().set(&EngineOptions::display, display));
                auto temporary = engine->events().subscribe<OptionsChanged>([](auto&) {});
            }
        });
    producers.clear();
    engine->processEvents();
    CHECK(revision == 101 && wakeups == 2);
    engine->shutdown();
    CHECK(!engine->options().reset());
    CHECK(other->state() == EngineState::running);
    engine.reset();
    survivor.disconnect();
}
void operations() {
    auto engine = Engine::create().value();
    auto noop = [](auto, auto&) { return Result<void>{}; };
    CHECK(!engine->submit(noop));
    CHECK(engine->start());
    std::promise<void> running, release;
    auto active = engine
                      ->submit([&](auto, auto& progress) {
                          progress(0.5);
                          running.set_value();
                          release.get_future().wait();
                          return Result<void>{};
                      })
                      .value();
    running.get_future().wait();
    CHECK(active.progress() == 0.5);
    CHECK(!active.pause() && !active.resume());
    auto queued = engine->submit(noop).value();
    queued.cancel();
    auto failed = engine->submit([](auto, auto&) -> Result<void> { throw 1; }).value();
    std::vector<OperationId> ids;
    auto record = [&](const auto& e) { ids.push_back(e.operation.id()); };
    auto a = engine->events().subscribe<OperationCompleted>(record);
    auto b = engine->events().subscribe<OperationCancelled>(record);
    auto c = engine->events().subscribe<OperationFailed>(record);
    release.set_value();
    while (ids.size() < 3) {
        engine->processEvents();
        std::this_thread::yield();
    }
    CHECK((ids == std::vector{active.id(), queued.id(), failed.id()}));
    CHECK(active.result() && active.progress() == 1);
    CHECK(queued.result().error().code == ErrorCode::cancelled);
    CHECK(failed.result().error().code == ErrorCode::internal);
    for (unsigned i = 0; i < engine->capabilities().pendingOperations; ++i) {
        auto op = engine->submit(noop).value();
        while (op.state() != OperationState::completed)
            std::this_thread::yield();
    }
    CHECK(engine->submit(noop).error().code == ErrorCode::resourceLimit);
    while (ids.size() != engine->capabilities().pendingOperations + 3)
        engine->processEvents();
    std::promise<void> entered;
    auto pending = engine
                       ->submit([&](std::stop_token token, auto&) -> Result<void> {
                           entered.set_value();
                           while (!token.stop_requested())
                               std::this_thread::yield();
                           return Error{ErrorCode::cancelled, "stopped"};
                       })
                       .value();
    entered.get_future().wait();
    auto backlog = engine->submit(noop).value();
#ifdef CHART_API_CHART_QUERIES
    RoutingProfile vessel;
    vessel.lengthMeters = 10;
    vessel.beamMeters = 3;
    vessel.draftMeters = 2;
    vessel.airDraftMeters = 14;
    auto invalid = engine->routing().validate({}, vessel);
    CHECK(!invalid.handle() && invalid.result().error().code == ErrorCode::invalidArgument);
    auto route = engine->routing().validate({{0, 0}, {0, .01}}, vessel);
    CHECK(route.handle() && route.result().error().code == ErrorCode::invalidState);
#endif
    engine->shutdown();
    engine->processEvents();
    CHECK(ids.size() == engine->capabilities().pendingOperations + 3);
    engine.reset();
    CHECK(pending.state() == OperationState::cancelled);
    CHECK(backlog.state() == OperationState::cancelled);
#ifdef CHART_API_CHART_QUERIES
    CHECK(route.result().error().code == ErrorCode::cancelled);
#endif
}
void shutdownRace() {
    for (int trial = 0; trial < 20; ++trial) {
        auto engine = Engine::create().value();
        CHECK(engine->start());
        std::promise<void> started;
        std::jthread writer([&] {
            auto o = engine->options().snapshot();
            started.set_value();
            for (;;) {
                ++o.display.width;
                auto result = engine->options().apply(o);
                if (!result) {
                    CHECK(result.error().code == ErrorCode::invalidState);
                    break;
                }
            }
        });
        started.get_future().wait();
        engine->shutdown();
        auto finalWidth = engine->options().snapshot().display.width;
        writer.join();
        CHECK(engine->options().snapshot().display.width == finalWidth);
    }
}
int main() {
    shutdownRace();
    transactions();
    callbacks();
    operations();
    for (int i = 0; i < 100; ++i) {
        auto e = Engine::create().value();
        CHECK(e->start());
        e->shutdown();
        e->shutdown();
    }
    std::cout << "Facade checks passed\n";
}
