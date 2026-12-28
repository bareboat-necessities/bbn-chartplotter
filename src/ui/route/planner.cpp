#include "planner.hpp"
#include <fstream>
#include <iostream>

namespace chart::app {
using ui::tr;
using namespace std::chrono;

api::Result<api::RoutingProfile> RoutePlanner::selectedProfile(api::Engine &e) const {
    auto active = e.routing().effectiveProfile();
    // A named active profile takes precedence. Keep the fix uncertainty
    // from the navigation facade when falling back to the setup vessel.
    if (boat && active && active.value().origin == api::ProfileOrigin::navigation) {
        auto vessel = *boat;
        vessel.horizontalPositionUncertaintyMeters = active.value().horizontalPositionUncertaintyMeters;
        return vessel;
    }
    if ((active && active.value().origin == api::ProfileOrigin::navigation) ||
        (!active && active.error().code == api::ErrorCode::unavailable))
        return e.routing().profile("default");
    return active;
}

// Snapshot sessions only. Never infer eligibility from an exported
// file or load a persisted result as current evidence.
void RoutePlanner::preview(api::Engine &engine, const std::filesystem::path &file) {
    std::ifstream input(file, std::ios::binary | std::ios::ate);
    auto size = input.tellg();
    if (size < 0 || size > (8 << 20))
        throw std::runtime_error("Cannot open preview GPX");
    std::string xml(static_cast<size_t>(size), char{});
    if (!input.seekg(0).read(xml.data(), size))
        throw std::runtime_error("Truncated preview GPX");
    auto points = api::readRouteGpx(xml);
    if (!points)
        throw std::runtime_error(points.error().message);
    auto profile = selectedProfile(engine);
    if (!profile)
        throw std::runtime_error("Select a routing profile before taking a route snapshot");
    editor.replace(std::move(points).value()).value();
    api::RoutingRequest request;
    request.vessel = profile.value();
    request.dataPolicy = api::RoutingDataPolicy::localCacheOnly;
    auto outcome = engine.routing().validatePassage(editor.points(), request).waitForResult();
    if (!outcome)
        throw std::runtime_error(outcome.error().message);
    result = outcome.value();
    geodesics.update(engine.actions().view(), engine.actions().viewport());
    if (result->hasValidatedRoute()) {
        if (engine.routing().needsRevalidation(result->preferred()))
            throw std::runtime_error("Route changed during snapshot validation");
        draw(engine, {}, true);
    } else {
        auto reason = result->issues.empty() ? "Check route evidence" : result->issues.front().reason;
        draw(engine, "UNVERIFIED GPX    " + reason, true);
    }
}

namespace {
// Each piece belongs to a single geodesic, with turns already split at the sweep axis.
// Adjacent pieces meet on a shared cross-section. Only the actual ends have round caps.
OverlayPolygon corridorStrip(std::span<const GeoPoint> piece, double radius, bool start, bool end,
                             OverlayPaths &outline) {
    std::vector<GeoPoint> port, starboard;
    auto bearing = geodesicInverse(piece[0], piece[1]).initialBearingDegrees;
    if (start)
        for (int k = 0; k < 12; ++k)
            port.push_back(geodesicDirect(piece.front(), bearing + 90 + 15 * k, radius));
    for (size_t i = 0; i < piece.size(); ++i) {
        if (i)
            bearing = geodesicInverse(piece[i - 1], piece[i]).finalBearingDegrees;
        port.push_back(geodesicDirect(piece[i], bearing - 90, radius));
        starboard.push_back(geodesicDirect(piece[i], bearing + 90, radius));
    }
    if (end)
        for (int k = 1; k <= 12; ++k)
            port.push_back(geodesicDirect(piece.back(), bearing - 90 + 15 * k, radius));

    OverlayPolygon strip;
    auto &ring = strip.rings.emplace_back(port);
    ring.insert(ring.end(), starboard.rbegin() + int(end), starboard.rend());
    if (!start)
        ring.push_back(ring.front());
    // Stroke just the two sides so there is no crossbar at a world-copy boundary.
    if (!start || !end) {
        outline.paths.push_back(std::move(port));
        outline.paths.push_back(std::move(starboard));
    }
    return strip;
}
} // namespace

void RoutePlanner::draw(chart_api::chart::Engine &engine, std::string message, bool preview) {
    using namespace chart_api::chart;
    OverlayBatch batch;
    auto add = [&](OverlayGeometry geometry, OverlayStyle style) {
        batch.upsert.push_back(
            {base + batch.upsert.size(), std::move(geometry), style, {.pickable = false, .zOrder = 100}});
    };
    auto addLine = [&](std::span<const Position> points, OverlayStyle style) {
        auto line = geodesics.route(points);
        if (!line.paths.empty())
            add(std::move(line), style);
    };
    const bool underway = guiding && live && active && (page == Page::console || page == Page::summary);
    const auto &displayed = underway ? active : result;
    auto current = underway ? activeIndex : selected;
    if (!preview && !visible) {
        // Remove the previous displayed geometry.
    } else if (displayed && displayed->hasValidatedRoute()) {
        const auto &routes = displayed->candidates;
        for (size_t j = routes.size(); j > 0; --j) {
            auto i = (current + j - 1) % routes.size();
            const auto &route = routes[i];
            const bool fillet = route.vessel.minimumTurningRadiusMeters > 0 && route.sweepAxis.size() > 2;
            if (i == current) {
                const auto &axis = route.sweepAxis.empty() ? route.waypoints : route.sweepAxis;
                for (size_t part = 1; part < axis.size(); ++part) {
                    double radius = route.sweepAxis.empty() ? route.corridorRadiusMeters
                                                            : route.sweepRadiiMeters.at(part - 1);
                    auto a = axis[part - 1], b = axis[part];
                    auto leg = geodesics.route(std::array{a, b});
                    // A stationary turn still has a swept area, even without a line.
                    if (a == b)
                        leg.paths.push_back({{a.longitude, a.latitude}, {b.longitude, b.latitude}});
                    constexpr auto edge = 0x7547239bU;
                    OverlayPaths outline;
                    for (size_t k = 0; k < leg.paths.size(); ++k) {
                        const auto &piece = leg.paths[k];
                        bool start = !k || leg.paths[k - 1].back() != piece.front();
                        bool end = k + 1 == leg.paths.size() || leg.paths[k + 1].front() != piece.back();
                        auto strip = corridorStrip(piece, radius, start, end, outline);
                        add(std::move(strip), {start && end ? edge : 0U, 0x337532c4U, 1, 10});
                    }
                    if (!outline.paths.empty())
                        add(std::move(outline), {edge, 0, 1});
                }
            }
            OverlayStyle style{i == current ? 0xffdf27cbU : 0xff967762U, 0, i == current ? 4. : 2.};
            if (fillet) {
                // Bow and stern extensions describe the sweep only.
                auto turns = route.sweepAxis;
                turns.front() = route.waypoints.front();
                turns.back() = route.waypoints.back();
                addLine(turns, style);
            } else
                addLine(route.waypoints, style);
            if (i == current) {
                if (underway && live->leg < route.legs.size()) {
                    const auto &leg = route.legs[live->leg];
                    addLine(std::array{leg.start, leg.end}, {0xff338020U, 0, 6.});
                }
                // Arc chords and hull extensions are not route points.
                if (!fillet)
                    for (auto p : route.waypoints)
                        add(OverlaySymbol{{p.longitude, p.latitude}, 0, OverlayGlyph::diamond},
                            {0xff441144U, 0xffffceffU, 1, 10});
                if (preview && message.empty())
                    message =
                        std::format("Plan {}/{}   {:.2f} NM   min depth {:.1f} m   UKC {:.1f} m", i + 1,
                                    routes.size(), routes[i].distanceNauticalMiles,
                                    *routes[i].minimumWaterDepthMeters, *routes[i].minimumUnderKeelClearanceMeters);
            }
        }
    } else {
        addLine(editor.points(), {0xff2233ccU, 0, 4.});
        if (result && !result->issues.empty() && result->issues.front().position) {
            auto p = *result->issues.front().position;
            add(OverlaySymbol{{p.longitude, p.latitude}, 0, OverlayGlyph::cross}, {0xff1414ebU, 0, 4, 22});
        }
        if (result)
            for (auto p : result->gaps)
                add(OverlaySymbol{{p.longitude, p.latitude}, 0, OverlayGlyph::diamond},
                    {0xff111177U, 0xff0055ffU, 2, 14});
        for (auto p : editor.points())
            add(OverlaySymbol{{p.longitude, p.latitude}, 0, OverlayGlyph::diamond},
                {0xff441144U, 0xffffceffU, 1, 12});
    }
    if (!preview) {
        notice = std::move(message);
    } else if (!message.empty())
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

void RoutePlanner::refreshMarks() {
    auto list = engine->routing().marks();
    marks.clear();
    if (list)
        marks = std::move(list).value();
    else
        notice = list.error().message;
}
void RoutePlanner::configure(const api::RoutingProfile &v) {
    vesselValues = {v.lengthMeters,
                    v.beamMeters,
                    v.draftMeters,
                    v.airDraftMeters,
                    v.minimumUnderKeelClearanceMeters,
                    v.minimumOverheadClearanceMeters,
                    v.minimumLateralClearanceMeters,
                    v.minimumTurningRadiusMeters,
                    v.horizontalPositionUncertaintyMeters,
                    v.chartPositionUncertaintyMeters,
                    v.depthUncertaintyMeters,
                    v.heightUncertaintyMeters,
                    v.squatAllowanceMeters,
                    v.motionAllowanceMeters,
                    v.crossTrackLimitMeters,
                    v.cruisingSpeedKnots};
    // The setup wizard only asks about keel and overhead margins. Never
    // silently interpret a field that wasn't asked as a confirmed zero.
    if (v.origin == api::ProfileOrigin::explicitInput)
        for (size_t i = 6; i < 15; ++i)
            vesselValues[i].reset();
    // Profiles saved before this limit existed load as zero, which no live
    // fix can meet. Ask instead of confirming it again.
    if (!(v.crossTrackLimitMeters > 0))
        vesselValues[14].reset();
    go(Page::boat);
}
void RoutePlanner::confirmProfile() {
    auto &a = vesselValues;
    for (size_t i = 0; i < 15; ++i)
        if (!a[i] || *a[i] < 0 || (i < 4 && *a[i] == 0)) {
            notice = tr("Invalid value");
            return;
        }
    api::RoutingProfile v = profile.value_or(api::RoutingProfile{});
    v.lengthMeters = a[0];
    v.beamMeters = a[1];
    v.draftMeters = a[2];
    v.airDraftMeters = a[3];
    v.minimumUnderKeelClearanceMeters = *a[4];
    v.minimumOverheadClearanceMeters = *a[5];
    v.minimumLateralClearanceMeters = *a[6];
    v.minimumTurningRadiusMeters = *a[7];
    v.horizontalPositionUncertaintyMeters = *a[8];
    v.chartPositionUncertaintyMeters = *a[9];
    v.depthUncertaintyMeters = *a[10];
    v.heightUncertaintyMeters = *a[11];
    v.squatAllowanceMeters = *a[12];
    v.motionAllowanceMeters = *a[13];
    v.crossTrackLimitMeters = *a[14];
    v.cruisingSpeedKnots = a[15];
    input("Vessel", profileName, [this, v](std::string name) mutable {
        v.name = name;
        auto saved = engine->routing().setActiveProfile(v);
        if (!saved) {
            notice = saved.error().message;
            return;
        }
        auto selected = engine->routing().effectiveProfile();
        if (!selected) {
            notice = selected.error().message;
            return;
        }
        profile = selected.value();
        profileName = name;
        confirmed = true;
        changed();
    });
}
void RoutePlanner::go(Page next) {
    cancel();
    const bool transition =
        (page == Page::console || page == Page::summary) != (next == Page::console || next == Page::summary);
    page = next;
    if (next != Page::edit && next != Page::nearby)
        adding = false;
    if (transition && guiding)
        draw(*engine, notice);
    offset = 0;
    minimized = false;
    if (next == Page::library || next == Page::profiles) {
        auto list = next == Page::library ? engine->routing().drafts() : engine->routing().profiles();
        names.clear();
        if (list)
            names = std::move(list).value();
        else
            notice = list.error().message;
    }
    if (next == Page::marks)
        refreshMarks();
}
void RoutePlanner::invalidate() {
    if (expiry)
        expiry->cancel();
    expiry.reset();
    if (task)
        task->cancel();
    task.reset();
    result.reset();
    repaired.reset();
    repair.reset();
    accepted = proposal = false;
    segment = selected = issue = 0;
    notice.clear();
}
void RoutePlanner::measure() {
    total = 0;
    auto &path = editor.points();
    for (size_t i = 1; i < path.size(); ++i) {
        auto a = path[i - 1], b = path[i];
        last = geodesicInverse({a.longitude, a.latitude}, {b.longitude, b.latitude});
        total += last.distanceMetres;
    }
}
void RoutePlanner::show(api::Engine &e) {
    measure();
    engine = &e;
    visible = true;
    refreshMarks();
    go(guiding ? Page::console : Page::edit);
    if (!guiding && !pending()) {
        auto current = selectedProfile(e);
        if (current) {
            profile = current.value();
            profileName = profile->name;
            confirmed = profile->origin != api::ProfileOrigin::explicitInput;
        } else
            profile.reset();
    }
    adding = editor.points().empty();
    draw(e, notice);
}
void RoutePlanner::hide(api::Engine &e) {
    cancel();
    if (submit)
        fieldKey(FieldKey::cancel);
    if (guiding) {
        go(Page::console);
        return;
    }
    visible = false;
    invalidate();
    draw(e, {});
}
void RoutePlanner::clear(api::Engine &e) {
    if (guiding)
        e.routing().stopGuidance();
    guiding = false;
    active.reset();
    live.reset();
    editor = {};
    savedName.clear();
    hide(e);
}
void RoutePlanner::convert(api::Engine &e, std::span<const GeoPoint> points) {
    if (points.size() < 2)
        return;
    invalidate();
    api::RouteDraft copy;
    for (auto p : points)
        copy.points.push_back({{p.latitude, p.longitude}});
    editor.apply(std::move(copy)).value();
    savedName.clear();
    show(e);
    go(Page::edit);
}
void RoutePlanner::changed(api::Result<void> status) {
    if (!status) {
        notice = tr(status.error().message);
        return;
    }
    invalidate();
    measure();
    if (editor.points().empty())
        point = 0;
    else
        point = std::min(point, editor.points().size() - 1);
    go(Page::edit);
    draw(*engine, {});
}
void RoutePlanner::append(api::RoutePoint p) {
    auto draft = editor.draft();
    draft.points.push_back(std::move(p));
    changed(editor.apply(std::move(draft)));
}
void RoutePlanner::mark(api::Engine &e, Position p, bool via) {
    if (!visible)
        show(e);
    const bool destination = !via && !editor.points().empty();
    if (editor.points().size() >= 2048) {
        notice = tr("Maximum 2048 points");
        return;
    }
    append({p});
    if (destination)
        check(true);
}
void RoutePlanner::ownship(api::Engine &e) {
    auto nav = e.navigation().snapshot();
    if (!visible)
        show(e);
    if (nav.stale || !nav.state.position || nav.state.fix < api::FixQuality::standard) {
        notice = tr("Fix lost");
        return;
    }
    changed(editor.insert(0, *nav.state.position));
    adding = true;
}
void RoutePlanner::restore(api::Engine &e) {
    if (!visible)
        show(e);
    auto saved = e.routing().loadRoute("viewer");
    if (!saved) {
        notice = saved.error().message;
        return;
    }
    changed(editor.replace(std::move(saved).value()));
    check(false);
}
void RoutePlanner::choose(api::Engine &e, bool vessel) {
    if (!visible)
        show(e);
    if (pending())
        changed();
    go(vessel ? Page::profiles : Page::modes);
}
void RoutePlanner::edit(api::Engine &e, Edit command) {
    if (!visible)
        show(e);
    switch (command) {
    case Edit::validate:
        check(false);
        return;
    case Edit::useRoute:
        if (proposal && reviewingResult())
            applyProposal();
        else
            go(Page::edit);
        return;
    case Edit::undo:
        if (editor.undo())
            changed();
        return;
    case Edit::redo:
        if (editor.redo())
            changed();
        return;
    case Edit::reverse:
        changed(editor.reverse());
        return;
    case Edit::removeLast:
        if (!editor.points().empty())
            changed(editor.erase(editor.points().size() - 1));
        return;
    }
}
void RoutePlanner::check(bool automatic, unsigned options, std::optional<size_t> leg) {
    const auto &points = editor.points();
    if (points.size() < 2 || (leg && *leg + 1 >= points.size())) {
        notice = tr("Add two points");
        return;
    }
    if (!profile) {
        go(Page::profiles);
        notice = tr("Select vessel");
        return;
    }
    if (!confirmed) {
        configure(*profile);
        return;
    }
    invalidate();
    go(Page::edit);
    adding = false;
    api::RoutingRequest request;
    request.start = points[leg.value_or(0)];
    request.destination = leg ? points[*leg + 1] : points.back();
    request.vessel = *profile;
    request.mode = mode;
    request.alternatives = options;
    request.departure = system_clock::now();
    request.accountForCurrents = profile->requireCurrents;
    request.accountForTides = profile->requireTides;
    if (!leg)
        for (size_t i = 1; i + 1 < points.size(); ++i)
            if (!editor.draft().points[i].generated)
                request.via.push_back(points[i]);
    if (request.via.size() > 32) {
        if (automatic) {
            draw(*engine, tr("Maximum 32 via points"));
            return;
        }
        // Exact validation retains every vertex, even on longer manual routes.
        request.via.clear();
    }
    proposal = automatic;
    repair = leg;
    task = automatic ? engine->routing().calculate(std::move(request))
                     : engine->routing().validatePassage(points, std::move(request));
    draw(*engine, tr("Checking"));
}
void RoutePlanner::applyProposal() {
    if (!reviewingResult() || !proposal)
        return;
    auto &path = result->candidates[selected];
    if (engine->routing().needsRevalidation(path)) {
        changed();
        notice = tr("Expired");
        return;
    }
    if (repaired)
        editor = std::move(*repaired);
    else if (auto status = editor.accept(path.waypoints); !status) {
        notice = tr(status.error().message);
        return;
    }
    repaired.reset();
    measure();
    proposal = false;
    accepted = true;
    go(Page::edit);
    draw(*engine, tr("Checked"));
}
bool RoutePlanner::finish(api::Engine &e) {
    if (!task) {
        auto now = steady_clock::now();
        if (!reviewing() || now < refresh)
            return false;
        refresh = now + seconds(1);
        if (guiding) {
            live = e.navigation().snapshot().route;
            if (live && page == Page::console && segment != live->leg) {
                segment = live->leg;
                draw(e, notice);
            }
        }
        if (reviewingResult() && (!guiding || result != active)) {
            // Named profiles may live on slow storage. Never reread them per frame.
            if (expiry) {
                using enum api::OperationState;
                auto state = expiry->state();
                if (state == queued || state == running || state == paused)
                    return guiding;
                if (!expiry->result()) {
                    changed();
                    notice = tr("Expired");
                    return true;
                }
                expiry.reset();
            }
            auto op = e.submit(
                [&e, plans = result, index = selected](std::stop_token stop, const auto &) -> api::Result<void> {
                    if (stop.stop_requested() || e.routing().needsRevalidation(plans->candidates[index]))
                        return api::Error{api::ErrorCode::invalidState, "Expired"};
                    return {};
                });
            if (op)
                expiry = op.value();
        }
        return guiding;
    }
    if (auto &op = task->handle(); op) {
        using enum api::OperationState;
        auto state = op.value().state();
        if (state == queued || state == running || state == paused)
            return false;
    }
    auto done = task->waitForResult();
    task.reset();
    if (!done) {
        changed();
        notice = done.error().message;
        return true;
    }
    result = done.value();
    if (!reviewingResult()) {
        proposal = false;
        using enum api::RouteStatus;
        switch (result->status) {
        case incompleteCoverage:
        case insufficientEvidence:
        case missingEnvironmentalData:
        case conditional:
            notice = tr("Incomplete data");
            break;
        case searchLimitReached:
            notice = tr("Search limit");
            break;
        case noFeasibleRoute:
            notice = tr("No passage found");
            break;
        case failed:
        case cancelled:
            notice = tr("Check failed");
            break;
        default:
            notice = tr("Blocked");
            break;
        }
        go(Page::issues);
        draw(e, notice);
        return true;
    }
    auto &path = result->preferred();
    if (e.routing().needsRevalidation(path)) {
        changed();
        notice = tr("Expired");
        return true;
    }
    if (repair) {
        repaired = editor;
        auto status = repaired->accept(path.waypoints, repair);
        if (!status) {
            changed();
            notice = tr(status.error().message);
            return true;
        }
        repair.reset();
        auto request = path.intent;
        request.via.clear();
        auto &points = repaired->draft().points;
        for (size_t i = 1; i + 1 < points.size(); ++i)
            if (!points[i].generated)
                request.via.push_back(points[i].position);
        if (request.via.size() > 32)
            request.via.clear();
        task = e.routing().validatePassage(repaired->points(), std::move(request));
        result.reset();
        draw(e, tr("Checking"));
        return true;
    }
    accepted = !proposal;
    go(proposal ? Page::proposal : Page::edit);
    draw(e, tr("Checked"));
    return true;
}
bool RoutePlanner::review(api::Engine &e, bool save) {
    if (save && guiding && active) {
        const auto &route = active->candidates[activeIndex];
        auto tracking = e.navigation().snapshot().route;
        if (!tracking || tracking->route != route.id)
            return false;
        auto status = e.routing().saveSession("viewer", route, tracking->leg);
        notice = status ? tr("Saved") : status.error().message;
        return true;
    }
    if (!reviewingResult())
        return false;
    if (save) {
        auto status = e.routing().saveRoute("viewer", result->candidates[selected]);
        notice = status ? tr("Saved") : status.error().message;
    } else if (proposal) {
        selected = (selected + 1) % result->candidates.size();
        draw(e, {});
    }
    return true;
}
void RoutePlanner::start(size_t leg) {
    if (!reviewingResult() || !accepted) {
        notice = tr("Check first");
        return;
    }
    auto &r = result->candidates[selected];
    if (guiding) {
        notice = tr("Stop active guidance first");
        return;
    }
    auto status = engine->routing().startGuidance(r.id, leg, editor.draft());
    if (!status) {
        notice = tr(status.error().message);
        return;
    }
    active = result;
    activeIndex = selected;
    activeDraft = editor.draft();
    guiding = true;
    live = engine->navigation().snapshot().route;
    adding = false;
    segment = 0;
    go(Page::console);
    draw(*engine, {});
}
void RoutePlanner::inspect(api::Engine &e, int direction, bool activate) {
    if (activate) {
        if (guiding) {
            e.routing().stopGuidance();
            guiding = false;
            active.reset();
            live.reset();
            go(Page::edit);
            draw(e, notice);
        } else
            start(segment);
        return;
    }
    if (editor.points().size() < 2)
        return;
    segment = std::clamp<int>(int(segment) + direction, 0, int(editor.points().size() - 2));
    insertion = editor.points()[segment];
    go(Page::leg);
}
void RoutePlanner::rejoin() {
    auto nav = engine->navigation().snapshot();
    if (!active || !nav.route || nav.stale || !nav.state.position || nav.state.fix < api::FixQuality::standard ||
        nav.state.fix == api::FixQuality::degraded) {
        notice = tr("Fix lost");
        return;
    }
    api::RouteDraft draft;
    draft.points.push_back({*nav.state.position});
    for (auto i = nav.route->leg + 1; i < activeDraft.points.size(); ++i)
        if (!activeDraft.points[i].generated || i + 1 == activeDraft.points.size())
            draft.points.push_back(activeDraft.points[i]);
    if (auto status = editor.apply(std::move(draft)); !status) {
        notice = tr(status.error().message);
        return;
    }
    changed();
    if (!active->candidates[activeIndex].legConditions.empty() || active->candidates[activeIndex].assumptions ||
        std::ranges::any_of(active->candidates[activeIndex].legs,
                            [](auto &leg) { return leg.waitAfterArrival.has_value(); })) {
        notice = tr("Refresh conditions before rerouting");
        return;
    }
    profile = active->candidates[activeIndex].vessel;
    check(true);
}
} // namespace chart::app
