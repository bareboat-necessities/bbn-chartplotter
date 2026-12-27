#pragma once
#include <bbn/chart/chartplotter.hpp>
#include <bbn/chart/coordinates.hpp>
#include <format>
#include <algorithm>
#include <iostream>
#include <fstream>

namespace chart::app {
class RoutePlanner {
    using Position = bbn::chart::GeoPosition;
    bbn::chart::RouteEditor editor;
    std::string profileName = "default";
    std::optional<bbn::chart::RoutingProfile> boat;
    bbn::chart::Result<bbn::chart::RoutingProfile> selectedProfile(bbn::chart::Engine &e) const {
        auto active = e.routing().effectiveProfile();
        // A named active profile takes precedence. Keep the fix uncertainty
        // from the navigation facade when falling back to the setup vessel.
        if (boat && active && active.value().origin == bbn::chart::ProfileOrigin::navigation) {
            auto vessel = *boat;
            vessel.horizontalPositionUncertaintyMeters = active.value().horizontalPositionUncertaintyMeters;
            return vessel;
        }
        if ((active && active.value().origin == bbn::chart::ProfileOrigin::navigation) ||
            (!active && active.error().code == bbn::chart::ErrorCode::unavailable))
            return e.routing().profile("default");
        return active;
    }
    std::size_t segment{};
    bbn::chart::RoutingMode mode{bbn::chart::RoutingMode::balanced};
    bool guiding{}, modeSelected{};
    std::optional<bbn::chart::RouteValidity> previousValidity;
    std::chrono::steady_clock::time_point refresh{};
    static constexpr std::array<std::string_view, 9> modes{"Balanced", "Distance",  "Fewest turns",
                                                           "Fastest",  "Clearance", "Fairways",
                                                           "Avoid openings", "Avoid locks", "Least delay"};
    std::optional<bbn::chart::RoutingTask> task;
    std::shared_ptr<const bbn::chart::RoutingResult> result;
    std::size_t selected{}, count{};
    static constexpr bbn::chart::OverlayId base = 1ULL << 46;

    void draw(bbn::chart::Engine &engine, std::string message, bool preview = false) {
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
                const auto &route = routes[i];
                const bool fillet = route.vessel.minimumTurningRadiusMeters > 0 && route.sweepAxis.size() > 2;
                for (auto p : fillet ? route.sweepAxis : route.waypoints)
                    line.points.push_back({p.longitude, p.latitude});
                if (fillet) {
                    // Bow and stern extensions describe the sweep only.
                    auto a = route.waypoints.front(), b = route.waypoints.back();
                    line.points.front() = {a.longitude, a.latitude};
                    line.points.back() = {b.longitude, b.latitude};
                }
                if (i == selected) {
                    const auto &candidate = routes[i];
                    const auto &axis = candidate.sweepAxis.empty() ? candidate.waypoints : candidate.sweepAxis;
                    for (size_t part = 1; part < axis.size(); ++part) {
                        double radius = candidate.sweepAxis.empty() ? candidate.corridorRadiusMeters
                                                                   : candidate.sweepRadiiMeters.at(part-1);
                        GeoPoint a{axis[part-1].longitude, axis[part-1].latitude}, b{axis[part].longitude, axis[part].latitude};
                        auto track = geodesicInverse(a, b);
                        OverlayPolygon strip;
                        auto &ring = strip.rings.emplace_back();
                        for (int k = 0; k <= 12; ++k)
                            ring.push_back(geodesicDirect(a, track.initialBearingDegrees + 90 + 15 * k, radius));
                        for (int k = 0; k <= 12; ++k)
                            ring.push_back(geodesicDirect(b, track.finalBearingDegrees - 90 + 15 * k, radius));
                        ring.push_back(ring.front());
                        add(std::move(strip), {0x7547239bU, 0x337532c4U, 1, 10});
                    }
                }
                add(line, {i == selected ? 0xffdf27cbU : 0xff967762U, 0, i == selected ? 4. : 2.});
                if (i == selected) {
                    if (guiding) {
                        auto &leg = routes[i].legs[segment];
                        OverlayPolyline active;
                        active.points = {{leg.start.longitude, leg.start.latitude},
                                         {leg.end.longitude, leg.end.latitude}};
                        add(active, {0xff338020U, 0, 6.});
                    }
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
            if (preview) {
                OverlayPolyline line;
                for (auto p : editor.points())
                    line.points.push_back({p.longitude, p.latitude});
                add(std::move(line), {0xff2233ccU, 0, 4.});
            }
            if (result)
                for (auto p : result->gaps)
                    add(OverlaySymbol{{p.longitude, p.latitude}, 0, OverlayGlyph::diamond},
                        {0xff111177U, 0xff0055ffU, 2, 14});
            for (auto p : editor.points())
                add(OverlaySymbol{{p.longitude, p.latitude}, 0, OverlayGlyph::diamond},
                    {0xff441144U, 0xffffceffU, 1, 12});
        }
        if (!message.empty())
            add(OverlayAnnotation{{20, 100}, message, true}, {0xff222222U, 0xffffddffU, 1, 16});
        for (size_t i = batch.upsert.size(); i < count; ++i)
            batch.remove.push_back(base + i);
        count = batch.upsert.size();
        auto applied = engine.overlays().apply(std::move(batch));
        if (!applied || !applied.value().rejected.empty()) {
            if (preview)
                throw std::runtime_error("Incomplete route preview overlay");
            std::cerr << "Cannot display route overlays\n";
        }
    }

public:
    void useBoat(bbn::chart::RoutingProfile profile) {
        profile.name = "My boat";
        boat = std::move(profile);
    }
    // Snapshot sessions only. Never infer eligibility from an exported
    // file or load a persisted result as current evidence.
    void preview(bbn::chart::Engine &engine, const std::filesystem::path &file) {
        std::ifstream input(file, std::ios::binary | std::ios::ate);
        auto size = input.tellg();
        if (size < 0 || size > (8<<20))
            throw std::runtime_error("Cannot open preview GPX");
        std::string xml(static_cast<size_t>(size), char{});
        if (!input.seekg(0).read(xml.data(), size))
            throw std::runtime_error("Truncated preview GPX");
        auto points = bbn::chart::readRouteGpx(xml);
        if (!points)
            throw std::runtime_error(points.error().message);
        auto profile = selectedProfile(engine);
        if (!profile)
            throw std::runtime_error("Select a routing profile before taking a route snapshot");
        editor.replace(std::move(points).value()).value();
        bbn::chart::RoutingRequest request;
        request.vessel = profile.value();
        request.dataPolicy = bbn::chart::RoutingDataPolicy::localCacheOnly;
        auto outcome = engine.routing().validatePassage(editor.points(), request).waitForResult();
        if (!outcome)
            throw std::runtime_error(outcome.error().message);
        result = outcome.value();
        if (result->hasValidatedRoute()) {
            if (engine.routing().needsRevalidation(result->preferred()))
                throw std::runtime_error("Route changed during snapshot validation");
            draw(engine, {}, true);
        } else {
            auto reason = result->issues.empty() ? "Check route evidence" : result->issues.front().reason;
            draw(engine, "UNVERIFIED GPX    " + reason, true);
        }
    }
    bool reviewing() const { return result && result->hasValidatedRoute(); }
    void restore(bbn::chart::Engine &e) {
        if (pending() || guiding)
            return;
        auto saved = e.routing().loadRoute("viewer");
        if (!saved) {
            draw(e, saved.error().message);
            return;
        }
        clear(e);
        editor.replace(std::move(saved).value()).value();
        edit(e, 'v');
    }
    bool pending() const { return task.has_value(); }
    void clear(bbn::chart::Engine &e) {
        if (task)
            task->cancel();
        task.reset();
        result.reset();
        editor = {};
        segment = 0;
        guiding = false;
        selected = 0;
        draw(e, {});
    }
    void mark(bbn::chart::Engine &e, Position p, bool via) {
        if (pending())
            return;
        if (guiding)
            return;
        if (result)
            clear(e);
        auto &points = editor.points();
        if (points.empty() || via) {
            if (points.size() >= 33) {
                draw(e, "Limit of 32 via points");
                return;
            }
            if (!editor.insert(points.size(), p))
                return;
            draw(e, "Planning: Ctrl+click destination, Ctrl+Shift+click via, Ctrl+Alt+Esc clear");
            return;
        }
        auto profile = selectedProfile(e);
        if (!profile) {
            draw(e, "Configure vessel with --save-vessel-profile default");
            return;
        }
        bbn::chart::RoutingRequest request;
        request.start = points.front();
        request.destination = p;
        request.via.assign(points.begin() + 1, points.end());
        request.vessel = profile.value();
        request.mode = modeSelected ? mode : request.vessel.preferredMode;
        request.alternatives = 3;
        task = e.routing().calculate(std::move(request));
        draw(e, "Calculating passage...");
    }
    void choose(bbn::chart::Engine &e, bool vessel) {
        if (pending() || guiding)
            return;
        if (vessel) {
            auto available = e.routing().profiles();
            if (!available || available.value().empty()) {
                draw(e, "Save a vessel profile first");
                return;
            }
            auto &names = available.value();
            auto current = selectedProfile(e);
            auto next = names.begin();
            if (current && current.value().origin != bbn::chart::ProfileOrigin::explicitInput) {
                auto it = std::ranges::find(names, current.value().name);
                if (it != names.end())
                    next = ++it;
            }
            const bool chooseBoat = boat && next == names.end();
            profileName = chooseBoat ? boat->name : next == names.end() ? names.front() : *next;
            if (!(chooseBoat ? e.routing().clearActiveProfile() : e.routing().setActiveProfile(profileName))) {
                draw(e, "Could not select vessel profile");
                return;
            }
            modeSelected = false;
        }
        if (auto profile = selectedProfile(e)) {
            profileName = profile.value().name;
            if (!modeSelected)
                mode = profile.value().preferredMode;
        }
        if (!vessel) {
            mode = static_cast<bbn::chart::RoutingMode>((static_cast<unsigned>(mode) + 1) % modes.size());
            modeSelected = true;
        }
        draw(e, std::format("Next plan   {}   {}", profileName, modes[static_cast<unsigned>(mode)]));
    }
    void ownship(bbn::chart::Engine &e) {
        if (pending() || guiding)
            return;
        auto nav = e.navigation().snapshot();
        using enum bbn::chart::FixQuality;
        if (nav.stale || !nav.state.position || nav.state.fix == absent || nav.state.fix == lost) {
            draw(e, "Current ownship position unavailable");
            return;
        }
        clear(e);
        mark(e, *nav.state.position, false);
    }
    void edit(bbn::chart::Engine &e, char action) {
        if (pending() || guiding)
            return;
        if (result) {
            if (result->hasValidatedRoute())
                editor.replace(result->candidates[selected].waypoints).value();
            result.reset();
            selected = segment = 0;
        }
        if (action == 'z')
            editor.undo();
        if (action == 'y')
            editor.redo();
        if (action == 'r')
            editor.reverse().value();
        if (action == 'd' && !editor.points().empty())
            editor.erase(editor.points().size() - 1).value();
        if (action == 'v') {
            auto profile = selectedProfile(e);
            if (!profile || editor.points().size() < 2) {
                draw(e, "Need a vessel profile and two points");
                return;
            }
            task = e.routing().validate(editor.points(), profile.value());
            draw(e, "Checking edited plan...");
            return;
        }
        draw(e, std::format("Editing {} points    Ctrl+Shift+click append    Ctrl+Alt+V validate",
                            editor.points().size()));
    }
    void inspect(bbn::chart::Engine &e, int direction, bool activate) {
        if (!result || !result->hasValidatedRoute())
            return;
        const auto &candidate = result->candidates[selected];
        if (activate) {
            previousValidity.reset();
            guiding = !guiding;
        }
        if (direction > 0 && segment + 1 < candidate.legs.size())
            ++segment;
        if (direction < 0 && segment)
            --segment;
        auto &leg = candidate.legs[segment];
        auto distance = leg.distanceNauticalMiles < .1 ? std::format("{:.1f} m", leg.distanceNauticalMiles * 1852.)
                                                       : std::format("{:.2f} NM", leg.distanceNauticalMiles);
        auto text = std::format("Leg {}/{}    {}    {:.0f} T    UKC {:.1f} m", segment + 1, candidate.legs.size(),
                                distance, leg.bearingTrue, *leg.minimumUnderKeelClearanceMeters);
        if (leg.minimumPassageWidthMeters)
            text += std::format("    Width {:.1f} m", *leg.minimumPassageWidthMeters);
        if (leg.estimatedArrival)
            text +=
                std::format("    ETA {:%H:%M} UTC", std::chrono::floor<std::chrono::minutes>(*leg.estimatedArrival));
        if (leg.minimumOverheadClearanceMeters)
            text += std::format("    Overhead {:.1f} m", *leg.minimumOverheadClearanceMeters);
        if (!leg.sources.empty())
            text += std::format("    {} ed. {}", leg.sources.front().cell, leg.sources.front().edition);
        if (guiding) {
            auto check = e.routing().monitor(candidate, segment, std::chrono::system_clock::now(), previousValidity);
            if (!check || check.value().validity != bbn::chart::RouteValidity::current) {
                guiding = false;
                draw(e, check && check.value().offRoute ? "Off route. Revalidate passage" :
                                                          "Check position and revalidate passage");
                return;
            }
            previousValidity = check.value().validity;
            auto current = e.routing().guidance(candidate, segment);
            if (current)
                text += std::format("    XTE {:.0f} m    DTW {:.0f} m", current.value().crossTrackMeters,
                                    current.value().distanceMeters);
            else {
                guiding = false;
                text += "    " + current.error().message;
            }
        }
        draw(e, text);
    }
    bool finish(bbn::chart::Engine &e) {
        if (!task) {
            auto now = std::chrono::steady_clock::now();
            if (!reviewing() || now < refresh)
                return false;
            refresh = now + std::chrono::seconds(1);
            if (!guiding && e.routing().needsRevalidation(result->candidates[selected])) {
                guiding = false;
                editor.replace(result->candidates[selected].waypoints).value();
                result.reset();
                selected = segment = 0;
                draw(e, "Route assessment expired. Validate again.");
                return true;
            }
            if (!guiding)
                return false;
            inspect(e, 0, false);
            return true;
        }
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
            std::string summary;
            if (!result->issues.empty()) {
                auto &issue = result->issues.front();
                summary = issue.reason;
                if (issue.feature)
                    summary += "    " + issue.feature->type + " " + issue.feature->sourceId;
            }
            draw(e, std::move(summary));
        }
        return true;
    }
    bool review(bbn::chart::Engine &e, bool save) {
        if (!result || !result->hasValidatedRoute())
            return false;
        if (guiding && !save)
            return false;
        if (!save)
            segment = 0;
        if (save) {
            auto status = guiding ? e.routing().saveSession("viewer", result->candidates[selected], segment)
                                  : e.routing().saveRoute("viewer", result->candidates[selected]);
            draw(e, status ? "Saved plan as viewer" : status.error().message);
        } else {
            selected = (selected + 1) % result->candidates.size();
            draw(e, {});
        }
        return true;
    }
};
} // namespace chart::app
