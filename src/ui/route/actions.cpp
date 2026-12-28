#include "planner.hpp"
#include <charconv>
#include <fstream>
namespace chart::app {
using ui::isolate;
using ui::tr;

void RoutePlanner::input(std::string name, std::string initial, std::function<void(std::string)> apply,
                         bool numeric) {
    field = tr(name);
    entry = std::move(initial);
    submit = std::move(apply);
    keyboardNumbers = numeric;
    offset = 0;
    SDL_StartTextInput();
}
void RoutePlanner::fieldKey(FieldKey key) {
    if (key == FieldKey::cancel || key == FieldKey::apply) {
        SDL_StopTextInput();
        auto apply = std::exchange(submit, {});
        if (key == FieldKey::apply && apply)
            apply(entry);
    } else {
        if (!entry.empty()) {
            auto n = entry.size() - 1;
            while (n && (entry[n] & 0xc0) == 0x80)
                --n;
            entry.resize(n);
        }
    }
}
void RoutePlanner::type(std::string_view text) {
    if (entry.size() + text.size() <= 256)
        entry += text;
}
std::vector<RoutePlanner::Item> RoutePlanner::items() {
    std::vector<Item> list;
    auto add = [&](std::string_view name, std::string icon, std::function<void()> fn, bool primary = false) {
        list.push_back({tr(name), std::move(icon), std::move(fn), primary});
    };
    auto link = [&](std::string_view name, std::string icon, Page target) {
        add(name, icon, [this, target] { go(target); });
    };
    auto back = [&](Page dest = Page::edit) { link("Back", "undo-iec", dest); };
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
        go(Page::edit);
        notice = tr("Saved");
    };
    auto open = [this](const std::string &key, bool join) {
        auto value = engine->routing().draft(key);
        if (!value) {
            notice = value.error().message;
            return;
        }
        if (join)
            changed(editor.append(value.value().draft));
        else {
            savedName = key;
            savedRevision = value.value().revision;
            changed(editor.apply(std::move(value).value().draft));
            adding = editor.points().empty();
        }
    };
    heading = draft.name.empty() ? tr("Routes") : draft.name;
    detail = notice;
    if (page == Page::tools)
        detail = (profile ? profileName : tr("Select vessel")) + " · " + tr(modes[static_cast<size_t>(mode)]);
    if (page == Page::library)
        detail = tr("Routes");
    if (task) {
        heading = tr("Checking");
        detail = profileName;
        add("Cancel", "undo-iec", [this] { changed(); });
        return list;
    }
    if ((page == Page::point || page == Page::details) && point >= count)
        go(Page::edit);
    if (page == Page::leg && segment + 1 >= count)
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
    case Page::edit: {
        heading += "  ·  " + isolate(MeasureTool::distanceText(total)) + "  ·  " + std::to_string(count);
        if (profile && profile->cruisingSpeedKnots && *profile->cruisingSpeedKnots > 0)
            heading += isolate(std::format("  {:.0f} min", total * 60 / 1852 / *profile->cruisingSpeedKnots));
        if (adding && notice.empty())
            detail = tr("Add") + " · " +
                     (count > 1 ? isolate(MeasureTool::bearingText(last.initialBearingDegrees) + "  " +
                                          MeasureTool::distanceText(last.distanceMetres))
                                : tr("Points"));
        if (detail.empty()) {
            if (count > 1)
                detail = isolate(MeasureTool::bearingText(last.initialBearingDegrees) + "  " +
                                 MeasureTool::distanceText(last.distanceMetres)) +
                         "  ·  ";
            detail += profile ? profileName : tr("Draft");
        }
        if (guiding)
            link("Guidance", "monitoring-route", Page::console);
        else if (accepted && reviewingResult())
            add("Start guidance", "monitoring-route", [this] { start(); }, true);
        else
            add("Add", "waypoint-add-iec", [this] { adding = !adding; }, adding);
        add("Undo", "undo-iec", [this] { edit(*engine, Edit::undo); });
        add("Check", "check-google", [this] { check(false); });
        link("More", "chart-layers", Page::tools);
        break;
    }
    case Page::tools:
        back();
        add("Auto route", "route-planning", [this] { check(true); }, true);
        link("Points", "waypoint-edit-iec", Page::points);
        add("Save", "check-google", [this, save] {
            if (!savedName.empty() && savedName == editor.draft().name)
                save(savedName, savedRevision);
            else
                input("Save", editor.draft().name, [save](auto text) { save(text, {}); });
        });
        link("Routes", "route", Page::library);
        link("Marks", "pin-selected-google", Page::marks);
        add("Add at center", "center-iec", [this] { append({position({frame.size.x / 2, frame.size.y / 2})}); });
        add("Ownship", "sensor-gps-full", [this] { ownship(*engine); });
        add("Reverse", "route", [this] { edit(*engine, Edit::reverse); });
        add("Redo", "undo-iec", [this] { edit(*engine, Edit::redo); });
        link("Vessel", "settings-iec", Page::profiles);
        link("Mode", "route-planning", Page::modes);
        link("GPX", "route-import-iec", Page::files);
        if (splitTail)
            add("Join", "route", [this] {
                auto r = editor.append(*splitTail);
                if (r)
                    splitTail.reset();
                changed(r);
            });
        if (guiding)
            link("Guidance", "monitoring-route", Page::console);
        if (accepted || guiding)
            add("Add", "waypoint-add-iec", [this] {
                go(Page::edit);
                adding = true;
            });
        add("Close", "sign-exit", [this] { hide(*engine); });
        break;
    case Page::points:
    case Page::overlap:
        back();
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
            back();
            link("Details", "waypoint-edit-iec", Page::details);
            add("Remove", "waypoint-delete-iec", [this] { changed(editor.erase(point)); });
            add("Check", "check-google", [this] { check(false); }, true);
            break;
        }
        back(Page::point);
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
                        double value{};
                        auto end = text.data() + text.size();
                        auto r = std::from_chars(text.data(), end, value);
                        if (r.ec != std::errc{} || r.ptr != end) {
                            notice = tr("Invalid value");
                            go(Page::edit);
                            return;
                        }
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
                    true);
            });
        }
        add("Symbol", "chart-spot-soundings-iec", [this] {
            input("Symbol", editor.draft().points[point].symbol, [this](auto text) {
                auto d = editor.draft();
                d.points[point].symbol = text;
                changed(editor.apply(std::move(d)));
            });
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
            add("Later", "route", [this] { changed(editor.reorder(point, point + 1)); });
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
        back();
        add("Insert", "waypoint-add-iec", [this] { changed(editor.insert(segment + 1, insertion)); });
        add("Reroute", "route-planning", [this] { check(true, 1, segment); });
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
        back(Page::tools);
        add("New", "waypoint-add-iec", [this] {
            savedName.clear();
            changed(editor.apply({}));
            adding = true;
        });
        if (!savedName.empty() && savedName == draft.name) {
            add("Rename", "waypoint-edit-iec", [this] {
                input("Rename", savedName, [this](auto text) {
                    auto r = engine->routing().renameDraft(savedName, text, savedRevision);
                    if (r) {
                        auto d = editor.draft();
                        savedName = d.name = text;
                        savedRevision = r.value();
                        changed(editor.apply(std::move(d)));
                    } else {
                        go(Page::edit);
                        notice = tr(r.error().message);
                    }
                });
            });
            add("Duplicate", "route", [this] {
                input("Duplicate", "", [this](auto text) {
                    auto r = engine->routing().duplicateDraft(savedName, text, savedRevision);
                    go(r ? Page::library : Page::edit);
                    notice = r ? tr("Saved") : tr(r.error().message);
                });
            });
            link("Delete", "waypoint-delete-iec", Page::confirmDelete);
        }
        add("Viewer", "route", [this] { restore(*engine); });
        for (auto &key : names) {
            list.push_back({key, "route", [open, key] { open(key, false); }});
            if (count)
                list.push_back({tr("Join") + " " + key, "waypoint-add-iec", [open, key] { open(key, true); }});
        }
        break;
    case Page::confirmDelete:
        back(Page::library);
        add("Delete", "waypoint-delete-iec", [this] {
            auto r = engine->routing().deleteDraft(savedName, savedRevision);
            if (r) {
                savedName.clear();
                changed();
            } else {
                go(Page::edit);
                notice = tr(r.error().message);
            }
        });
        break;
    case Page::marks:
        back();
        for (auto &mark : marks) {
            list.push_back({mark.name, "pin-selected-google", [this, mark] { append(mark); }});
            if (!mark.mark.empty())
                add("Delete", "waypoint-delete-iec", [this, mark] {
                    pendingMark = mark;
                    go(Page::confirmMark);
                });
        }
        break;
    case Page::nearby:
        back();
        add("Add", "waypoint-add-iec", [this] { append({insertion}); });
        for (auto &m : nearby)
            list.push_back({m.name, "pin-selected-google", [this, m] { append(m); }});
        break;
    case Page::confirmMark:
        heading = pendingMark.name;
        back();
        add("Delete", "waypoint-delete-iec", [this] {
            auto r = engine->routing().deleteMark(pendingMark.name);
            if (r)
                go(Page::marks);
            else
                notice = r.error().message;
        });
        break;
    case Page::profiles:
        back();
        add("New", "waypoint-add-iec", [this] {
            changed();
            profile.reset();
            profileName = "";
            configure({});
            vesselValues = {};
        });
        if (boat)
            add("My boat", "sensor-gps-full", [this] {
                auto status = engine->routing().clearActiveProfile();
                if (!status) {
                    notice = status.error().message;
                    return;
                }
                profile = boat;
                profileName = boat->name;
                confirmed = false;
                changed();
                configure(*boat);
            });
        for (auto &key : names)
            list.push_back({key, "route", [this, key] {
                                auto r = engine->routing().setActiveProfile(key);
                                if (!r) {
                                    notice = r.error().message;
                                    return;
                                }
                                auto value = selectedProfile(*engine);
                                if (value) {
                                    profile = value.value();
                                    profileName = key;
                                    confirmed = true;
                                    changed();
                                    configure(*profile);
                                }
                            }});
        if (profile)
            add("Details", "chart-info", [this] { configure(*profile); });
        break;
    case Page::boat: {
        heading = profileName + " · m";
        detail = notice.empty() ? tr("Vessel") : notice;
        back(Page::profiles);
        add("Save", "check-google", [this] { confirmProfile(); }, true);
        constexpr std::array keys{"Length", "Beam",    "Draft",   "Air draft", "UKC",   "Overhead", "Lateral", "Turn",
                                  "GPS ±",  "Chart ±", "Depth ±", "Height ±",  "Squat", "Motion",   "XTE ±",
                                  "kn"};
        for (size_t i = 0; i < keys.size(); ++i) {
            auto value = vesselValues[i];
            auto text = value ? std::format("{}", *value) : "";
            list.push_back({tr(keys[i]) + " " + (value ? text : "—"), "", [this, i, text, key = keys[i]] {
                                auto before = offset;
                                input(
                                    key, text,
                                    [this, i, before](auto text) {
                                        offset = before;
                                        if (text.empty()) {
                                            vesselValues[i].reset();
                                            return;
                                        }
                                        double n{};
                                        auto end = text.data() + text.size();
                                        auto r = std::from_chars(text.data(), end, n);
                                        if (r.ec != std::errc{} || r.ptr != end || !(n >= 0 && std::isfinite(n))) {
                                            notice = tr("Invalid value");
                                            return;
                                        }
                                        notice.clear();
                                        vesselValues[i] = n;
                                    },
                                    true);
                            }});
        }
        break;
    }
    case Page::modes:
        back();
        for (size_t i = 0; i < modes.size(); ++i)
            add(
                modes[i], "route-planning",
                [this, i] {
                    mode = api::RoutingMode(i);
                    changed();
                },
                i == size_t(mode));
        break;
    case Page::files:
        back();
        add("Import", "route-import-iec", [this] {
            input("GPX", "route.gpx", [this](std::string path) {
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
                auto next = editor;
                if (route && !next.apply(doc.route)) {
                    notice = tr("Invalid GPX");
                    return;
                }
                if (!doc.marks.empty() && !engine->routing().importMarks(doc.marks)) {
                    notice = tr("Failed");
                    return;
                }
                if (route) {
                    savedName.clear();
                    editor = std::move(next);
                    changed();
                }
                if (!doc.marks.empty())
                    go(Page::marks);
            });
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
                    } else
                        doc.route = editor.draft();
                    auto saved = api::exportGpx(file, doc);
                    notice = saved ? tr("Saved") : tr(saved.error().message);
                });
            });
        break;
    case Page::issues: {
        heading = notice;
        back();
        if (result && !result->issues.empty()) {
            auto &i = result->issues[issue];
            detail = tr(i.reason);
            if (i.leg)
                heading += std::format(" · {} ", *i.leg + 1);
            if (i.feature)
                heading += " " + i.feature->type;
            if (i.requiredMeters && i.availableMeters)
                heading += std::format("  {:.1f}/{:.1f} m", *i.availableMeters, *i.requiredMeters);
            add("Show issue", "warning-google", [this] {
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
        add("Auto route", "route-planning", [this] { check(true); }, true);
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
        add("Back", "undo-iec", [this] { changed(); });
        if (!repaired && result->candidates.size() == 1)
            add("Compare", "route-planning", [this] { check(true, 3); });
        if (result->candidates.size() > 1)
            add("Next", "route", [this] { review(*engine, false); });
        add("Use route", "check-google", [this] { applyProposal(); }, true);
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
