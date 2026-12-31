#pragma once
#include <chart_api/chart/tools/pack_process.hpp>
#include <chart_api/chart/tools/profile.hpp>
#include <chart_api/chart/engine.hpp>
#include <atomic>
#include <map>
#include <mutex>
#include <set>
#include <sstream>
#include <future>
#include <thread>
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
    PackProcess process;
    std::string notice;
    std::future<api::Result<Report>> result;
    std::mutex mutex;
    std::map<std::string, Event> events;
    std::atomic_bool changed{};
    using Clock = std::chrono::steady_clock;
    Clock::time_point lastEvent{};
    std::function<void(const Report &)> done;

  public:
    std::string error;
    // Destroyed first. The worker cannot outlive its progress mailbox.
    std::optional<std::jthread> task;

    explicit Installation(PackProcess handler = {}, std::string_view terms = {}) : process(std::move(handler)), notice(terms) {}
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
    const std::string &agreement() const { return notice; }
    void start(api::EngineOptions options, Request request, std::function<void(const Report &)> success) {
        if (task)
            return;
        error.clear();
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
        // Both hosts use the same storage implementation. In the viewer
        // the supplied process uses the live engine and its pack mounts.
        // Setup can switch drives, so it creates a scope for that location.
        auto run = [this, options = std::move(options), request = std::move(request)]
                   (std::stop_token stop) mutable -> api::Result<Report> {
            std::ostringstream log;
            if (process)
                return process(request, stop, log);
            auto made = api::Engine::create(std::move(options));
            if (!made)
                return made.error();
            auto &storage = made.value()->storage();
            notice = storage.noaaAgreement();
            return storage.processPacks(request, stop, log);
        };
        std::packaged_task<api::Result<Report>(std::stop_token)> work(std::move(run));
        result = work.get_future();
        task.emplace(std::move(work));
        done = std::move(success);
    }
    bool poll(bool discard = false) {
        if (!task || result.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
            return false;
        task.reset();
        auto callback = std::move(done);
        if (discard)
            return true;
        try {
            auto report = result.get();
            if (report)
                callback(report.value());
            else
                error = report.error().message;
        } catch (const std::exception &e) {
            error = e.what();
        }
        return true;
    }
};
} // namespace chart::app::setup
