#include "planner.hpp"
#include <charconv>
#include <fstream>
namespace chart::app {
using ui::isolate;
using ui::tr;

namespace {
std::optional<double> number(std::string text) {
    std::ranges::replace(text, ',', '.');
    double value{};
    const auto end = text.data() + text.size();
    const auto r = std::from_chars(text.data(), end, value);
    if (r.ec != std::errc{} || r.ptr != end || !std::isfinite(value))
        return {};
    return value;
}
} // namespace
void RoutePlanner::input(std::string name, std::string initial, std::function<void(std::string)> apply, Keys kind) {
    field = tr(name);
    entry.open(std::move(initial), kind == Keys::name);
    placeholder.clear();
    submit = std::move(apply);
    keys = kind;
    offset = 0;
    SDL_StartTextInput();
}
void RoutePlanner::fieldKey(FieldKey key) {
    if (key == FieldKey::cancel || key == FieldKey::apply) {
        SDL_StopTextInput();
        auto apply = std::exchange(submit, {});
        offset = 0;
        if (key == FieldKey::apply && apply)
            apply(entry.text);
    } else
        entry.erase();
}
void RoutePlanner::useUnit(bool inFeet) {
    if (std::exchange(feet, inFeet) == inFeet)
        return;
    const auto convert = [this](std::string &text) {
        if (const auto old = number(text))
            text = std::format("{:.1f}", feet ? *old / .3048 : *old * .3048);
    };
    // A number that was typed is meant in the new unit. One that was there keeps its size.
    if (entry.selected)
        convert(entry.text);
    convert(placeholder);
}
void RoutePlanner::step(int direction) {
    const double size = keys == Keys::speed || feet ? .5 : .1;
    const auto old = number(entry.text.empty() ? placeholder : entry.text);
    entry.text = std::format("{:.1f}", std::max(0., (std::round(old.value_or(0) / size) + direction) * size));
    entry.changed = entry.selected = true;
}
RoutePlanner::Item RoutePlanner::boatItem(std::string_view name, route::BoatField which) {
    const bool speed = which == route::speed;
    const auto edit = [this, which, speed, name = std::string(name)] {
        const auto old = boatValue(which);
        input(
            name, old ? std::format("{:.1f}", !speed && feet ? *old / .3048 : *old) : "",
            [this, which, speed](std::string text) {
                if (!entry.changed)
                    return; // An estimate stays an estimate.
                notice.clear();
                if (text.empty()) {
                    boatValues[which].reset();
                    return;
                }
                const auto value = number(std::move(text));
                if (!value || *value < 0 || ((which <= route::airDraft || speed) && *value == 0)) {
                    notice = tr("Invalid value");
                    return;
                }
                boatValues[which] = !speed && feet ? *value * .3048 : *value;
            },
            speed ? Keys::speed : Keys::measure);
        // Erasing the number brings the estimate back.
        if (const auto guess = route::estimate(hull, boatValues[route::length], which))
            placeholder = std::format("{:.1f}", !speed && feet ? *guess / .3048 : *guess);
    };
    return {tr(name), "", edit, which == route::length && !boatValue(which) ? Item::Look::primary : Item::Look::normal,
            boatText(which)};
}
std::vector<RoutePlanner::Item> RoutePlanner::items() {
    using enum Item::Look;
    std::vector<Item> list;
    auto add = [&](std::string_view name, std::string icon, std::function<void()> fn, Item::Look look = normal) {
        list.push_back({tr(name), std::move(icon), std::move(fn), look});
    };
    auto link = [&](std::string_view name, std::string icon, Page target) {
        add(name, icon, [this, target] { go(target); });
    };
    const auto when = [](bool ok, Item::Look look = normal) { return ok ? look : disabled; };
    auto &draft = editor.draft();
    auto &pts = draft.points;
    auto count = pts.size();
    auto name = [&](size_t i) { return pts[i].name.empty() ? MeasureTool::pointName(i) : pts[i].name; };
    auto save = [this](std::string text, std::optional<api::DraftRevision> expected) {
        auto copy = editor.draft();
        copy.name = text;
        auto status = engine->routing().saveDraft(copy, expected);
        if (!status) {
            if (expected && status.error().code == api::ErrorCode::invalidState)
                savedName.clear(); // Keep this edit available for Save under another name.
            go(Page::edit);
            notice = tr(status.error().message);
            return;
        }
        savedName = text;
        savedRevision = status.value();
        // Saving a name alone preserves the geometry assessment.
        editor.apply(std::move(copy)).value();
        savedCopy = editor.draft();
        go(Page::edit);
        notice = tr("Saved");
    };
    auto length = [](const std::vector<api::RoutePoint> &points) {
        double metres = 0;
        for (size_t i = 1; i < points.size(); ++i)
            metres += geodesicInverse({points[i - 1].position.longitude, points[i - 1].position.latitude},
                                      {points[i].position.longitude, points[i].position.latitude})
                          .distanceMetres;
        return isolate(MeasureTool::distanceText(metres));
    };
    auto library = [&] {
        add("Saved", "save-proposal", [this] { go(Page::library); }, when(savedCount));
        list.back().value = std::to_string(savedCount);
    };
    auto vessel = [&] {
        add("Boat", boatIcon(), [this] { chooseBoat(); });
        list.back().value = profile && confirmed ? profileName : "—";
    };
    // Charted rules and notes along the checked route.
    auto cautions = [&] {
        if (!reviewingResult() || result->candidates.at(selected).advisories.empty())
            return;
        add("Cautions", "warning-google", [this] {
            issue = noteLine = 0;
            go(Page::cautions);
        });
        list.back().value = std::to_string(result->candidates.at(selected).advisories.size());
    };
    auto undo = [&] {
        add("Undo", "undo-iec", [this] {
            const bool placing = adding;
            edit(*engine, Edit::undo);
            place(placing);
        });
    };
    heading = draft.name.empty() ? tr("Routes") : draft.name;
    detail = notice;
    if (page == Page::tools && detail.empty())
        detail = (profile ? profileName : tr("Select vessel")) + " · " + tr(modes[static_cast<size_t>(mode)]);
    if (task) {
        heading = tr("Checking");
        detail = profileName;
        add("Cancel", "close-google", [this] { changed(); });
        return list;
    }
    if ((page == Page::cautions && (!reviewingResult() || result->candidates.at(selected).advisories.empty())) ||
        ((page == Page::point || page == Page::details) && point >= count) ||
        (page == Page::leg && segment + 1 >= count) ||
        ((page == Page::saved || page == Page::confirmDelete) && !picked))
        go(Page::edit);
    auto split = [this](size_t i) {
        auto tail = editor.splitDraft(i);
        if (!tail) {
            notice = tail.error().message;
            return;
        }
        splitTail = std::move(tail).value();
        changed();
    };
    switch (page) {
    case Page::home:
        heading = tr("Routes");
        add("New", "waypoint-add-iec", [this] { begin(); }, primary);
        list.push_back({draft.name.empty() ? tr("Draft") : draft.name, "edit-google", [this] { go(Page::edit); }, normal,
                        isolate(MeasureTool::distanceText(total))});
        library();
        vessel();
        break;
    case Page::edit: {
        const auto leg = isolate(MeasureTool::bearingText(last.initialBearingDegrees) + "  " +
                                 MeasureTool::distanceText(last.distanceMetres));
        heading = draft.name.empty() ? "" : draft.name + "  ·  ";
        heading += count > 1 ? isolate(MeasureTool::distanceText(total)) : tr("New");
        if (count > 1 && profile && profile->cruisingSpeedKnots && *profile->cruisingSpeedKnots > 0)
            heading += isolate(std::format("  ·  {:.0f} min", total * 60 / 1852 / *profile->cruisingSpeedKnots));
        if (adding) {
            if (notice.empty()) {
                detail = tr("Tap the chart") + ": " + MeasureTool::pointName(count);
                if (count > 1 && frame.size.x >= 480)
                    detail += "  ·  " + leg;
            }
            if (count || !unsaved.empty())
                undo();
            else
                add("Ownship", "sensor-gps-full", [this] { ownship(*engine); }, when(hasFix()));
            add("Add at center", "center-iec", [this] { append({position({frame.size.x / 2, frame.size.y / 2})}); });
            if (count) {
                add("Auto route", "route-planning", [this] { check(true); }, when(count > 1));
                list.push_back({"", "check-google", [this] { place(false); }, when(count > 1, primary)});
            } else {
                library();
                vessel();
            }
            break;
        }
        if (detail.empty())
            detail = accepted && reviewingResult()         ? tr("Checked") + "  ·  " + profileName
                     : result && !result->issues.empty() ? tr(result->issues.front().reason)
                                                         : tr("Draft") + "  ·  " + tr("Check first");
        if (guiding)
            link("Guidance", "monitoring-route", Page::console);
        else if (accepted && reviewingResult())
            add("Start guidance", "monitoring-route", [this] { start(); }, primary);
        else
            add("Auto route", "route-planning", [this] { check(true); }, primary);
        add("Check", "check-google", [this] { check(false); });
        if (accepted)
            cautions();
        add("Add", "waypoint-add-iec", [this] { place(true); });
        undo();
        list.back().header = true;
        link("More", "more-google", Page::tools);
        break;
    }
    case Page::tools:
        add("New", "waypoint-add-iec", [this] { begin(); });
        library();
        add("Save", "check-google", [this, save] {
            if (!savedName.empty() && savedName == editor.draft().name)
                save(savedName, savedRevision);
            else
                input("Save", freeName(editor.draft().name.empty() ? today() : editor.draft().name),
                      [save](auto text) { save(text, {}); });
        });
        link("Points", "waypoint-edit-iec", Page::points);
        link("Marks", "pin-selected-google", Page::marks);
        add("Reverse", "route", [this] { edit(*engine, Edit::reverse); });
        add("Redo", "redo-iec", [this] { edit(*engine, Edit::redo); });
        vessel();
        link("Mode", "route-planning", Page::modes);
        link("GPX", "route-import-iec", Page::files);
        if (hasFix())
            add("Ownship", "sensor-gps-full", [this] { ownship(*engine); });
        if (splitTail)
            add("Join", "route", [this] {
                auto r = editor.append(*splitTail);
                if (r)
                    splitTail.reset();
                changed(r);
            });
        break;
    case Page::points:
    case Page::overlap:
        for (size_t j = 0; j < (page == Page::points ? count : overlap.size()); ++j) {
            auto i = page == Page::points ? j : overlap[j];
            if (i < count)
                list.push_back({std::to_string(i + 1) + " " + name(i),
                                pts[i].generated ? "route-planning" : "pin-selected-google", [this, i] {
                                    point = i;
                                    locate = editor.points()[i];
                                    go(Page::point);
                                }});
        }
        break;
    case Page::point:
    case Page::details: {
        auto &p = pts[point];
        heading = name(point) + "  ·  " + tr(p.generated ? "Turn" : "Pinned");
        detail = isolate(std::format("{:.6f}°, {:.6f}°   {}   {:.0f} m", p.position.latitude, p.position.longitude,
                                     p.symbol, p.arrivalRadiusMeters));
        if (page == Page::point) {
            add("Remove", "waypoint-delete-iec", [this] { changed(editor.erase(point)); });
            link("Details", "waypoint-edit-iec", Page::details);
            break;
        }
        add("Name", "waypoint-edit-iec", [this] {
            input("Name", editor.draft().points[point].name, [this](auto text) {
                auto d = editor.draft();
                d.points[point].name = text;
                changed(editor.apply(std::move(d)));
            });
        });
        for (int field = 0; field < 3; ++field) {
            auto title = field == 0 ? "Latitude" : field == 1 ? "Longitude" : "Radius";
            add(title, "center-iec", [this, title, field] {
                auto &p = editor.draft().points[point];
                input(
                    title,
                    std::format("{}", field == 0   ? p.position.latitude
                                      : field == 1 ? p.position.longitude
                                                   : p.arrivalRadiusMeters),
                    [this, field](std::string text) {
                        const auto entered = number(std::move(text));
                        if (!entered) {
                            notice = tr("Invalid value");
                            return;
                        }
                        const double value = *entered;
                        auto d = editor.draft();
                        auto &p = d.points[point];
                        if (field == 2) {
                            p.arrivalRadiusMeters = value;
                            changed(editor.apply(std::move(d)));
                        } else {
                            if (field == 0)
                                p.position.latitude = value;
                            else
                                p.position.longitude = value;
                            changed(editor.move(point, p.position));
                        }
                    },
                    Keys::number);
            });
        }
        add("Symbol", "chart-spot-soundings-iec", [this] {
            input("Symbol", editor.draft().points[point].symbol, [this](auto text) {
                auto d = editor.draft();
                d.points[point].symbol = text;
                changed(editor.apply(std::move(d)));
            }, Keys::text);
        });
        add(p.stop ? "Pass" : "Stop", "monitoring-route", [this] {
            auto d = editor.draft();
            auto &p = d.points[point];
            p.stop = !p.stop;
            changed(editor.apply(std::move(d)));
        });
        if (point && point + 1 < count && !p.stop) {
            add(p.generated ? "Pin" : "Unpin", "pin-selected-google", [this] {
                auto d = editor.draft();
                auto &p = d.points[point];
                p.generated = !p.generated;
                changed(editor.apply(std::move(d)));
            });
            add("Split", "route", [this, split] { split(point); });
        }
        add("Save mark", "pin-selected-google", [this] {
            input("Save mark", editor.draft().points[point].name, [this](auto text) {
                auto p = editor.draft().points[point];
                p.name = text;
                auto result = engine->routing().saveMark(p);
                refreshMarks();
                notice = result ? tr("Saved") : result.error().message;
                go(Page::edit);
            });
        });
        if (point)
            add("Earlier", "undo-iec", [this] { changed(editor.reorder(point, point - 1)); });
        if (point + 1 < count)
            add("Later", "redo-iec", [this] { changed(editor.reorder(point, point + 1)); });
        break;
    }
    case Page::leg: {
        auto a = pts[segment].position, b = pts[segment + 1].position;
        auto track = geodesicInverse({a.longitude, a.latitude}, {b.longitude, b.latitude});
        heading = name(segment) + " → " + name(segment + 1) + "   " + MeasureTool::distanceText(track.distanceMetres);
        detail = MeasureTool::bearingText(track.initialBearingDegrees);
        if (profile && profile->cruisingSpeedKnots && *profile->cruisingSpeedKnots > 0)
            detail += std::format("  {:.0f} min", track.distanceMetres * 60 / 1852 / *profile->cruisingSpeedKnots);
        if (accepted && reviewingResult()) {
            auto &l = result->candidates[selected].legs.at(segment);
            if (l.minimumUnderKeelClearanceMeters)
                detail += std::format("   UKC {:.1f} m", *l.minimumUnderKeelClearanceMeters);
            if (!l.sources.empty())
                detail += "   " + l.sources.front().cell;
        }
        // Only this leg. The rest of the route stays as it is.
        add("Auto route", "route-planning", [this] { check(true, 1, segment); }, primary);
        add("Insert", "waypoint-add-iec", [this] { changed(editor.insert(segment + 1, insertion)); });
        add("Split", "route", [this] {
            auto copy = editor;
            if (auto r = copy.insert(segment + 1, insertion); !r) {
                notice = r.error().message;
                return;
            }
            auto tail = copy.splitDraft(segment + 1);
            if (!tail) {
                notice = tail.error().message;
                return;
            }
            splitTail = std::move(tail).value();
            changed(editor.apply(copy.draft()));
        });
        break;
    }
    case Page::library:
        heading = tr("Saved");
        if (engine->routing().loadRoute("viewer"))
            add("Viewer", "monitoring-route", [this] { restore(*engine); });
        for (auto &key : names)
            list.push_back({key, "route", [this, key] {
                                auto value = engine->routing().draft(key);
                                if (!value) {
                                    notice = tr(value.error().message);
                                    return;
                                }
                                picked = std::move(value).value();
                                go(Page::saved);
                            }, savedName == key ? Item::Look::chosen : normal});
        break;
    case Page::saved: {
        const auto &key = picked->draft.name;
        heading = key;
        if (detail.empty())
            detail = length(picked->draft.points) + "  ·  " + tr("Points") + " " +
                     std::to_string(picked->draft.points.size());
        add("Use route", "check-google", [this] {
            auto [route, revision] = *std::exchange(picked, {});
            auto key = route.name;
            open(std::move(route), std::move(key), revision);
        }, primary);
        add("Join", "route", [this] { changed(editor.append(picked->draft)); }, when(count));
        add("Rename", "edit-google", [this] {
            input("Rename", picked->draft.name, [this](auto text) {
                const auto old = picked->draft.name;
                auto r = engine->routing().renameDraft(old, text, picked->revision);
                if (!r) {
                    notice = tr(r.error().message);
                    return;
                }
                picked->draft.name = text;
                picked->revision = r.value();
                if (savedName == old) {
                    auto d = editor.draft();
                    savedName = d.name = savedCopy.name = text;
                    savedRevision = r.value();
                    editor.apply(std::move(d)).value();
                }
                notice = tr("Saved");
            });
        });
        add("Duplicate", "content-copy-google", [this] {
            input("Duplicate", freeName(picked->draft.name), [this](auto text) {
                auto r = engine->routing().duplicateDraft(picked->draft.name, text, picked->revision);
                if (r)
                    go(Page::library);
                notice = r ? tr("Saved") : tr(r.error().message);
            });
        });
        link("Delete", "delete", Page::confirmDelete);
        break;
    }
    case Page::confirmDelete:
        heading = picked->draft.name;
        add("Delete", "delete", [this] {
            const auto key = picked->draft.name;
            auto r = engine->routing().deleteDraft(key, picked->revision);
            if (!r) {
                notice = tr(r.error().message);
                return;
            }
            picked.reset();
            if (savedName == key)
                savedName.clear();
            go(Page::library);
        }, primary);
        break;
    case Page::marks:
        heading = tr("Marks");
        for (auto &mark : marks)
            list.push_back({mark.name, "pin-selected-google", [this, mark] {
                                pendingMark = mark;
                                go(Page::mark);
                            }});
        break;
    case Page::nearby:
        // Several things are under the finger.
        heading = tr("Marks");
        add("Add", "waypoint-add-iec", [this] { append({insertion}); });
        for (auto &m : nearby)
            list.push_back({m.name, "pin-selected-google", [this, m] { append(m); }});
        break;
    case Page::mark:
        heading = pendingMark.name;
        if (detail.empty())
            detail = isolate(std::format("{:.6f}°, {:.6f}°", pendingMark.position.latitude,
                                         pendingMark.position.longitude));
        add("Add", "waypoint-add-iec", [this] { append(pendingMark); }, primary);
        add("Show", "location-generic", [this] { locate = pendingMark.position; });
        link("Delete", "delete", Page::confirmMark);
        break;
    case Page::confirmMark:
        heading = pendingMark.name;
        add("Delete", "delete", [this] {
            auto r = engine->routing().deleteMark(pendingMark.name);
            if (r)
                go(Page::marks);
            else
                notice = tr(r.error().message);
        }, primary);
        break;
    case Page::profiles: {
        heading = tr("Boat");
        const auto use = [this](api::RoutingProfile value, std::string name, bool complete) {
            profile = std::move(value);
            profileName = std::move(name);
            confirmed = complete;
            const auto wanted = std::exchange(resume, {});
            changed();
            if (wanted)
                check(*wanted);
            else if (!confirmed)
                configure(*profile);
        };
        for (auto &key : names)
            list.push_back({key, "ship-sailboat", [this, key, use] {
                                auto r = engine->routing().setActiveProfile(key);
                                auto value = r ? selectedProfile(*engine) : r.error();
                                if (value)
                                    use(value.value(), key, true);
                                else
                                    notice = tr(value.error().message);
                            }, profile && confirmed && profileName == key ? Item::Look::chosen : normal});
        if (boat && (boat->lengthMeters || boat->beamMeters || boat->draftMeters || boat->airDraftMeters))
            add("My boat", "sensor-gps-full", [this, use] {
                if (!boatReady) {
                    configure(*boat); // The form asks for the rest.
                    return;
                }
                auto status = engine->routing().clearActiveProfile();
                if (status)
                    use(*boat, boat->name, false);
                else
                    notice = tr(status.error().message);
            });
        if (profile)
            add("Edit", "edit-google", [this] { configure(*profile); });
        add("New", "widget-add-google", [this] { configure({}); });
        break;
    }
    case Page::boat: {
        const bool known = boatValue(route::length).has_value();
        heading = boatName;
        if (detail.empty())
            detail = !known ? tr("Enter the length. The rest is estimated.")
                     : std::ranges::all_of(std::array{route::beam, route::draft, route::airDraft},
                                           [&](auto i) { return boatValues[i].has_value(); })
                         ? tr("Dimensions")
                         : "≈  " + tr("Estimated. Check before use.");
        for (auto type : route::hulls) {
            const auto [title, icon] = type == route::Hull::sail    ? std::pair{"Sailing yacht", "ship-sailboat"}
                                       : type == route::Hull::motor ? std::pair{"Motorboat", "ship-yacht"}
                                                                    : std::pair{"Catamaran", "bbn-catamaran"};
            add(title, icon, [this, type] { hull = type; }, type == hull ? Item::Look::chosen : normal);
        }
        list.push_back(boatItem("Length", route::length));
        if (!known)
            break;
        list.push_back(boatItem("Beam", route::beam));
        list.push_back(boatItem("Boat draft", route::draft));
        list.push_back(boatItem("Air draft", route::airDraft));
        list.push_back(boatItem("Cruising speed", route::speed));
        link("Clearance", "", Page::margins);
        {
            // Below the keel and to each side, as the check adds them up.
            const auto sum = [&](std::initializer_list<route::BoatField> fields) {
                double metres = 0;
                for (auto i : fields)
                    metres += boatValue(i).value_or(0);
                if (feet)
                    metres /= .3048;
                return metres < 10 ? std::format("{:.1f}", metres) : std::format("{:.0f}", metres);
            };
            list.back().value = "↕ " + sum({route::underKeel, route::chartDepth, route::squat, route::motion}) + "  ↔ " +
                                sum({route::lateral, route::position, route::chartPosition, route::crossTrack}) +
                                (feet ? " ft" : " m");
        }
        list.push_back({tr("Name"), "", [this] {
                            input("Name", boatName, [this](auto text) {
                                if (!text.empty())
                                    boatName = text;
                            });
                        }, normal, boatName});
        add("Save", "check-google", [this] { confirmProfile(); }, primary);
        break;
    }
    case Page::margins: {
        heading = tr("Clearance");
        // Show what changes when editing the steering tolerance. The
        // turning radius itself is a different, independently set value.
        if (detail.empty()) {
            const auto metres = [&](route::BoatField field) { return boatValue(field).value_or(0); };
            const double extra = metres(route::position) + metres(route::chartPosition) +
                                 metres(route::lateral) + metres(route::crossTrack);
            const double side = .25 + 1.001 * (.5 * metres(route::beam) + extra);
            const double units = feet ? .3048 : 1.;
            detail = std::format("{} {:.1f} {} · {} {:.1f} {}", tr("Each side"), side / units, feet ? "ft" : "m",
                                 tr("XTE ±"), metres(route::crossTrack) / units, feet ? "ft" : "m");
        }
        for (auto [title, which] : {std::pair{"Under-keel clearance", route::underKeel},
                                    std::pair{"Overhead clearance", route::overhead},
                                    std::pair{"Lateral", route::lateral},
                                    std::pair{"Turn", route::turn},
                                    std::pair{"GPS ±", route::position},
                                    std::pair{"Chart ±", route::chartPosition},
                                    std::pair{"Depth ±", route::chartDepth},
                                    std::pair{"Height ±", route::chartHeight},
                                    std::pair{"Squat", route::squat},
                                    std::pair{"Motion", route::motion},
                                    std::pair{"XTE ±", route::crossTrack}})
            list.push_back(boatItem(title, which));
        // An explicit edit for confined water. Keep the GPS and chart
        // allowances, and require the usual Save before changing a profile.
        if (boatValue(route::crossTrack).value_or(0) > 3.) {
            add("Set XTE", "", [this] { boatValues[route::crossTrack] = 3.; });
            list.back().value = feet ? "9.8 ft" : "3.0 m";
        }
        break;
    }
    case Page::modes:
        heading = tr("Mode");
        for (size_t i = 0; i < modes.size(); ++i)
            add(
                modes[i], "route-planning",
                [this, i] {
                    mode = api::RoutingMode(i);
                    changed();
                },
                i == size_t(mode) ? Item::Look::chosen : normal);
        break;
    case Page::files:
        add("Import", "route-import-iec", [this] {
            const auto read = [this](std::string path) {
                go(Page::edit);
                std::ifstream file(std::filesystem::path(std::u8string_view(
                                       reinterpret_cast<const char8_t *>(path.data()), path.size())),
                                   std::ios::binary | std::ios::ate);
                auto n = file.tellg();
                if (n < 0 || n > (8 << 20)) {
                    notice = tr("Invalid GPX");
                    return;
                }
                std::string bytes(size_t(n), 0);
                if (!file.seekg(0).read(bytes.data(), n)) {
                    notice = tr("Invalid GPX");
                    return;
                }
                auto data = api::readGpx(bytes);
                if (!data) {
                    notice = tr(data.error().message);
                    return;
                }
                auto &doc = data.value();
                const bool route = !doc.route.points.empty() || !doc.route.name.empty();
                if (route && !api::RouteEditor{}.apply(doc.route)) {
                    notice = tr("Invalid GPX");
                    return;
                }
                if (!doc.marks.empty() && !engine->routing().importMarks(doc.marks)) {
                    notice = tr("Failed");
                    return;
                }
                if (route)
                    open(doc.route);
                if (!doc.marks.empty())
                    go(Page::marks);
            };
            input("GPX", "route.gpx", read, Keys::text);
        });
        for (bool standalone : {false, true})
            add(standalone ? "Marks" : "Export", "route-export-iec", [this, standalone] {
                input("GPX", standalone ? "marks.gpx" : "route.gpx", [this, standalone](std::string path) {
                    go(Page::edit);
                    auto file = std::filesystem::path(
                        std::u8string_view(reinterpret_cast<const char8_t *>(path.data()), path.size()));
                    api::GpxDocument doc;
                    if (standalone) {
                        auto stored = engine->routing().marks();
                        if (!stored) {
                            notice = tr("Failed");
                            return;
                        }
                        doc.marks = std::move(stored).value();
                    } else {
                        doc.route = editor.draft();
                        if (accepted && reviewingResult()) {
                            const auto &plan = result->candidates.at(selected);
                            if (plan.waypoints == editor.points()) {
                                try {
                                    doc.routeDescription = api::gpxPassageNotes(plan);
                                } catch (const std::length_error &) {
                                    notice = tr("Invalid GPX");
                                    return;
                                }
                            }
                        }
                    }
                    auto saved = api::exportGpx(file, doc);
                    notice = saved ? tr("Saved") : tr(saved.error().message);
                }, Keys::text);
            });
        break;
    case Page::issues: {
        heading = notice;
        if (result && !result->issues.empty()) {
            auto &i = result->issues[issue];
            detail = tr(i.reason);
            // Names the position that failed before the reason.
            if (const auto colon = i.reason.find(": "); colon != i.reason.npos)
                detail = tr(i.reason.substr(0, colon)) + ": " + tr(i.reason.substr(colon + 2));
            if (i.leg)
                heading += std::format(" · {} ", *i.leg + 1);
            if (i.feature)
                heading += " " + i.feature->type;
            if (i.chart && !i.chart->cell.empty())
                heading += " · " + i.chart->cell;
            const bool beside = i.featureDistanceMeters && *i.featureDistanceMeters >= .1 && i.endpointRadiusMeters;
            if (i.requiredMeters && i.availableMeters) {
                if (i.status == api::RouteStatus::insufficientDepth) {
                    const auto at = i.reason.find(": ");
                    detail = at == i.reason.npos ? "" : tr(i.reason.substr(0, at)) + " · ";
                    detail += beside ? tr("Nearby depth") : tr("Depth");
                } else
                    detail += " · " + tr("Available");
                detail += std::format(" {:.2f} m\n{} {:.2f} m", *i.availableMeters, tr("Required"), *i.requiredMeters);
            }
            if (beside)
                detail += std::format("\n{} {:.1f} m · {} {:.1f} m", tr("Offset"), *i.featureDistanceMeters,
                                      tr("Checked radius"), *i.endpointRadiusMeters);
            add("Show issue", "warning-google", [this] {
                noteLine = nextNoteLine;
                if (noteLine)
                    return;
                auto &i = result->issues[issue];
                if (i.position)
                    locate = i.position;
                else if (!result->gaps.empty())
                    locate = result->gaps.front();
                else if (i.leg && *i.leg + 1 < editor.points().size()) {
                    auto a = editor.points()[*i.leg], b = editor.points()[*i.leg + 1];
                    auto leg = geodesicInverse({a.longitude, a.latitude}, {b.longitude, b.latitude});
                    auto mid =
                        geodesicDirect({a.longitude, a.latitude}, leg.initialBearingDegrees, leg.distanceMetres / 2);
                    locate = Position{mid.latitude, mid.longitude};
                }
                issue = (issue + 1) % result->issues.size();
            });
        }
        add("Chart data", "chart-info", [this] { chartData = true; });
        vessel();
        list.back().action = [this] {
            // Try again with the new numbers.
            const auto again = previous;
            notice.clear();
            configure(*profile);
            resume = again;
        };
        if (profile && result && !result->issues.empty() && result->issues[issue].endpointRadiusMeters) {
            add("Clearance", "", [this] {
                const auto again = previous;
                notice.clear();
                configure(*profile);
                resume = again;
                go(Page::margins);
            });
        }
        if (result && !result->nearbyWater.empty()) {
            double farthest = 0;
            for (const auto &place : result->nearbyWater)
                farthest = std::max(farthest, place.distanceMeters);
            add("Move to water", "route-planning", [this] { moveToWater(); }, primary);
            detail += "\n" + tr("Move to water") + " · " + tr("Distance") + " " +
                      isolate(MeasureTool::distanceText(farthest));
        } else if (!searched)
            add("Auto route", "route-planning", [this] { check(true, 1, previous ? previous->leg : std::nullopt); }, primary);
        break;
    }
    case Page::cautions: {
        const auto &notes = result->candidates.at(selected).advisories;
        const auto &note = notes.at(issue % notes.size());
        heading = std::format("{}/{}  ·  {}", issue % notes.size() + 1, notes.size(), tr(note.reason));
        if (note.chart)
            detail = note.chart->cell;
        auto text = note.name;
        if (!note.note.empty())
            text += (text.empty() ? "" : text.ends_with('.') ? " " : ". ") + note.note;
        if (!text.empty())
            detail = isolate(text) + "  ·  " + detail;
        add("Show", "warning-google", [this, at = note.position] { locate = at; }, when(note.position.has_value()));
        add("Next", "chevron-right-google", [this] {
            noteLine = nextNoteLine;
            issue += !noteLine;
        }, when(notes.size() > 1, primary));
        break;
    }
    case Page::proposal: {
        auto &r = result->candidates.at(selected);
        heading = std::format("{}/{}  ·  {:.2f} NM  ·  {} {}", selected + 1, result->candidates.size(),
                              r.distanceNauticalMiles, r.legs.size() - 1, tr(r.legs.size() == 2 ? "Turn" : "Turns"));
        if (r.duration)
            heading += std::format(" · {} min", std::chrono::ceil<std::chrono::minutes>(*r.duration).count());
        detail = profileName + " · " + tr(modes[size_t(r.intent.mode)]);
        if (r.minimumUnderKeelClearanceMeters)
            detail += std::format("  UKC {:.1f} m", *r.minimumUnderKeelClearanceMeters);
        if (r.minimumOverheadClearanceMeters)
            detail += std::format("  ↕ {:.1f} m", *r.minimumOverheadClearanceMeters);
        if (!r.sources.empty())
            detail += "  " + r.sources.front().cell;
        if (r.assumptions)
            detail += "  " + r.assumptions->soundingDatum;
        cautions();
        if (!repaired && result->candidates.size() == 1)
            add("Compare", "route-planning", [this] { check(true, 3); });
        if (result->candidates.size() > 1)
            add("Next", "route", [this] { review(*engine, false); });
        add("Use route", "check-google", [this] { applyProposal(); }, primary);
        break;
    }
    case Page::summary:
    case Page::console:
        if (page == Page::summary && live) {
            auto action = [this](api::Result<void> r) {
                notice = r ? "" : tr(r.error().message);
                live = engine->navigation().snapshot().route;
            };
            link("Back", "monitoring-route", Page::console);
            add(live->suspended ? "Resume" : "Pause", "monitoring-route", [this, action] {
                action(live->suspended ? engine->routing().resumeGuidance() : engine->routing().suspendGuidance());
            });
            add("Next", "check-google", [this, action, revision = live->revision, leg = live->leg] {
                action(engine->routing().confirmNextLeg(revision, leg));
            });
            add("Stop", "sign-exit", [this] { inspect(*engine, 0, true); });
            add("Rejoin", "route-planning", [this] { rejoin(); });
            add("Edit", "waypoint-edit-iec", [this] { changed(); });
        }
        break;
    }
    return list;
}
} // namespace chart::app
