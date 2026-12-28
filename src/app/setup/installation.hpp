#pragma once
#include "../config/profile.hpp"
#include <bbn/chart/engine.hpp>
#include <atomic>
#include <map>
#include <mutex>
#include <set>
#include <sstream>
namespace chart::app::setup {
using Action = api::PackAction;
using Stage = api::PackInstallStage;
using Event = api::PackInstallProgress;
using Request = api::PackRequest;
using Report = api::PackReport;
inline Request verifyBase() {
    Request r;
    r.action = Action::verify;
    r.ids = {"world-shapes"};
    r.ensurePortrayal = true;
    return r;
}
// Queue owner lives on the SDL thread. Only the event mailbox is shared.
class Installation {
    std::mutex mutex;
    std::map<std::string, Event> events;
    std::atomic_bool changed{};
    using Clock = std::chrono::steady_clock;
    Clock::time_point lastEvent{};
    std::unique_ptr<api::Engine> engine;
    std::function<void(const Report &)> done;

  public:
    std::optional<api::PackTask> task;
    std::string error;
    ~Installation() {
        if (task)
            task->operation.cancel();
        engine.reset();
    }
    bool progressChanged() const { return changed.load(); }
    bool quiet() {
        std::lock_guard lock(mutex);
        return !events.empty() && Clock::now() - lastEvent >= std::chrono::seconds(8);
    }
    auto snapshot() {
        std::lock_guard lock(mutex);
        changed = false;
        return events;
    }
    void clear() {
        std::lock_guard lock(mutex);
        events.clear();
        changed = false;
    }
    std::string agreement() const { return std::string(engine->storage().noaaAgreement()); }
    void start(api::EngineOptions options, Request request, std::function<void(const Report &)> success) {
        if (task)
            return;
        error.clear();
        auto made = api::Engine::create(std::move(options));
        if (!made) {
            error = made.error().message;
            return;
        }
        engine = std::move(made.value());
        auto running = engine->start();
        if (!running) {
            error = running.error().message;
            return;
        }
        if (!request.preview && (request.action == Action::install || request.action == Action::installMedia ||
                                 request.action == Action::verify)) {
            clear();
            request.onProgress = [this](const Event &e) {
                std::lock_guard lock(mutex);
                lastEvent = Clock::now();
                events[e.packId] = e;
                changed = true;
            };
        }
        auto queued = engine->storage().packs(std::move(request));
        if (!queued) {
            error = queued.error().message;
            return;
        }
        task = std::move(queued.value());
        done = std::move(success);
    }
    bool poll(bool discard = false) {
        if (!task)
            return false;
        using enum api::OperationState;
        auto state = task->operation.state();
        if (state == queued || state == running || state == paused)
            return false;
        auto result = task->result();
        auto callback = std::move(done);
        task.reset();
        if (discard)
            return true;
        if (result)
            callback(*result.value());
        else
            error = result.error().message;
        return true;
    }
};
} // namespace chart::app::setup
