#pragma once
#include <bbn/chart/chartplotter.hpp>
#include <format>
#include <iostream>

namespace chart::app {
class RoutePlanner {
    using Position = bbn::chart::GeoPosition;
    std::vector<Position> points;
    std::optional<bbn::chart::RoutingTask> task;
    std::shared_ptr<const bbn::chart::RoutingResult> result;
    std::size_t selected{}, count{};
    static constexpr bbn::chart::OverlayId base = 1ULL << 46;

    void draw(bbn::chart::Engine &engine, std::string message) {
        using namespace bbn::chart;
        OverlayBatch batch;
        auto add = [&](OverlayGeometry geometry, OverlayStyle style) {
            batch.upsert.push_back(
                {base + batch.upsert.size(), std::move(geometry), style, {.pickable = false, .zOrder = 100}});
        };
        if (result && result->hasValidatedRoute()) {
            const auto &routes = result->candidates;
            for (size_t j = routes.size(); j > 0; --j) {
                auto i = (selected + j - 1) % routes.size();
                OverlayPolyline line;
                for (auto p : routes[i].waypoints)
                    line.points.push_back({p.longitude, p.latitude});
                add(line, {i == selected ? 0xffdf27cbU : 0xff967762U, 0, i == selected ? 4. : 2.});
                if (i == selected) {
                    for (auto p : line.points)
                        add(OverlaySymbol{p, 0, OverlayGlyph::diamond}, {0xff441144U, 0xffffceffU, 1, 9});
                    if (message.empty())
                        message =
                            std::format("Plan {}/{}   {:.2f} NM   min depth {:.1f} m   UKC {:.1f} m", i + 1,
                                        routes.size(), routes[i].distanceNauticalMiles,
                                        *routes[i].minimumWaterDepthMeters, *routes[i].minimumUnderKeelClearanceMeters);
                }
            }
        } else {
            for (auto p : points)
                add(OverlaySymbol{{p.longitude, p.latitude}, 0, OverlayGlyph::diamond},
                    {0xff441144U, 0xffffceffU, 1, 12});
        }
        if (!message.empty())
            add(OverlayAnnotation{{20, 100}, message, true}, {0xff222222U, 0xffffddffU, 1, 16});
        for (size_t i = batch.upsert.size(); i < count; ++i)
            batch.remove.push_back(base + i);
        count = batch.upsert.size();
        auto applied = engine.overlays().apply(std::move(batch));
        if (!applied || !applied.value().rejected.empty())
            std::cerr << "Cannot display route overlays\n";
    }

public:
    bool pending() const { return task.has_value(); }
    void clear(bbn::chart::Engine &e) {
        if (task)
            task->cancel();
        task.reset();
        result.reset();
        points.clear();
        selected = 0;
        draw(e, {});
    }
    void mark(bbn::chart::Engine &e, Position p, bool via) {
        if (pending())
            return;
        if (result)
            clear(e);
        if (points.empty() || via) {
            points.push_back(p);
            draw(e, "Planning: Ctrl+click destination, Ctrl+Shift+click via, Ctrl+Esc clear");
            return;
        }
        auto profile = e.routing().profile("default");
        if (!profile) {
            draw(e, "Configure vessel with --save-vessel-profile default");
            return;
        }
        bbn::chart::RoutingRequest request;
        request.start = points.front();
        request.destination = p;
        request.via.assign(points.begin() + 1, points.end());
        request.vessel = profile.value();
        request.alternatives = 3;
        task = e.routing().calculate(std::move(request));
        draw(e, "Calculating passage...");
    }
    bool finish(bbn::chart::Engine &e) {
        if (!task)
            return false;
        if (auto &op = task->handle(); op) {
            using enum bbn::chart::OperationState;
            auto state = op.value().state();
            if (state == queued || state == running || state == paused)
                return false;
        }
        auto done = task->waitForResult();
        task.reset();
        if (!done)
            draw(e, done.error().message);
        else {
            result = done.value();
            draw(e, result->issues.empty() ? std::string{} : result->issues.front().reason);
        }
        return true;
    }
    bool review(bbn::chart::Engine &e, bool save) {
        if (!result || !result->hasValidatedRoute())
            return false;
        if (save) {
            auto status = e.routing().saveRoute("viewer", result->candidates[selected]);
            draw(e, status ? "Saved plan as viewer" : status.error().message);
        } else {
            selected = (selected + 1) % result->candidates.size();
            draw(e, {});
        }
        return true;
    }
};
} // namespace chart::app
