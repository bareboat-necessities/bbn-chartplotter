#pragma once
#include "bus.hpp"
#include "charts/pack_context.hpp"
#include "core/coordinates.hpp"
#include "navigation_state.hpp"
#include "overlay_state.hpp"
#include <atomic>
#include <deque>
#include <set>
namespace chart {
class WorkerPool;
class ResourceManager;
} // namespace chart
namespace chart_api::chart::detail {
using Clock = std::chrono::steady_clock;
struct Scene;
struct Surface {
    virtual ~Surface() = default;
    virtual std::shared_ptr<::chart::WorkerPool> inspectionPool() = 0;
    virtual std::shared_ptr<::chart::ResourceManager> inspectionBudget() = 0;
    virtual Presentation& presentation() = 0;
    virtual SurfaceSize size() const = 0;
    virtual void resize() = 0;
    virtual void update(Scene&) = 0;
    virtual std::vector<OverlayHit> pick(Point, double) = 0;
    virtual OverlayBatchResult apply(Scene&, OverlayBatch) = 0;
#ifdef CHART_API_CHART_QUERIES
    virtual PickResult features(Point, double) = 0;
#endif
    virtual bool present(Scene&, Image*) = 0;
    virtual void save(const std::filesystem::path&, Image) = 0;
    virtual std::string name() const = 0;
};
struct Target {
    virtual ~Target() = default;
    virtual std::unique_ptr<Surface> open(Scene&) = 0;
};
struct Transition {
    Point from, to;
    Clock::time_point start;
    std::chrono::milliseconds duration;
};
struct Scene {
    static ::chart::PackContext packRegistry(Rendering& rendering) { return rendering.scene.mounts; }
    ::chart::PackContext mounts = std::make_shared<::chart::pack_roots_detail::Registry>();
    Actions actions{*this};
    Rendering rendering{*this};
    Engine* engine{};
#ifdef CHART_API_CHART_QUERIES

    std::shared_ptr<QueryState> queryState;
    Queries queries{*this};
    static Scene& from(Queries& q) { return q.scene; }
    void sample() { queries.sample(); }
#endif
    NavigationData nav;
    Navigation navigation{*this};
    void navigate(OverlayBatch&);
    OverlayState overlayState;
    Overlays overlays{*this};
    Layers layers{*this};
    std::shared_ptr<Events::Bus> bus;
    Options& options;
    EngineOptions settings;
    ::chart::Navigation camera;
    SurfaceSize size;
    Viewport rect;
    bool suspended{}, customRect{}, running{}, closed{}, dirty{}, animating{}, reload{}, providersChanged{},
        stackChanged{};
    std::atomic_bool pending{};
    std::uint64_t revision{};
    std::deque<View> past, future;
    View home;
    FrameStatistics stats;
    // Publish small values together. Never hold this mutex during renderer
    // calls, scheduler calls or event delivery.
    struct Snapshot {
        View view;
        Point viewport;
        SurfaceSize size;
        Viewport rect;
        std::array<bool, static_cast<size_t>(Layer::count)> requested{}, available{};
        bool loading{}, failed{}, limited{}, attached{};
    };
    mutable std::mutex snapshotMutex;
    Snapshot published{};
    FrameStatistics presented{};
    void publishState() {
        std::lock_guard lock(snapshotMutex);
        published = {camera.view(), camera.viewport(), size,   rect,    requested,
                     available,     loading,           failed, limited, bool(surface)};
    }
    Snapshot snapshot() const {
        std::lock_guard lock(snapshotMutex);
        return published;
    }
    void publishStats() {
        std::lock_guard lock(snapshotMutex);
        presented = stats;
    }
    std::optional<Transition> transition;
    std::optional<Clock::time_point> settle, stationDeadline;
    std::vector<ChartEntry> stack;
    StackSummary painted;
    std::set<std::string, std::less<>> hidden, editions;
    std::string reference;
    bool single{}, loading{}, failed{}, limited{};
    std::array<bool, static_cast<size_t>(Layer::count)> requested{}, available{};
    std::unique_ptr<Surface> surface;
#ifndef CHART_API_CHART_CAMERA_ONLY
    std::atomic_bool weatherGpuLimited{};
    Radar radar{*this};
    Weather weather{*this};
#endif
    Scene(Events&, Options&);
    Point middle() const { return {rect.x + rect.width / 2, rect.y + rect.height / 2}; }
    Point local(Point p) const { return {p.x - rect.x, p.y - rect.y}; }
    void changed(View before, bool remember = true);
    void invalidate();
    void wake();
    void sync();
    void tick();
    void close();
    void configure(const EngineOptions&, bool initial);
    void push(std::deque<View>&, View);
};
} // namespace chart_api::chart::detail
