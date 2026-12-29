#include "wizard.hpp"
#include "../pack_manager.hpp"
#include <chart_api/chart/palette.hpp>
#include "../../app/setup/installation.hpp"
#include "../../app/setup/cart.hpp"
#include "../../app/setup/progress.hpp"
#include "world_map.hpp"
#include "../../ui_widgets/pointer.hpp"
#include "../viewer_interaction.hpp"
#ifdef CHART_API_STANDALONE_SETUP
#include <chart_api/chart/adapters/sdl.hpp>
#endif
#include <chart_api/chart/language.hpp>
#include <format>
#include <chart_api/chart/text_layout.hpp>
#include <charconv>
#include <cctype>
#include <cstdlib>
#include <iostream>
#include <ranges>
namespace chart::app::setup {
bool ready(api::EngineOptions c) {
    std::error_code ec;
    if (!fs::is_directory(directory(c), ec))
        return false;
    c.network = {.offline = true};
    auto engine = api::Engine::create(c);
    if (!engine)
        return false;
    std::ostringstream log;
    auto &storage = engine.value()->storage();
    if (!storage.processPacks(verifyBase(), {}, log))
        return false;
    // An update leaves the revisions that the viewer showed at that moment.
    // A failure to delete them must not keep the viewer from starting.
    Request leftovers;
    leftovers.action = Action::prune;
    static_cast<void>(storage.processPacks(leftovers, {}, log));
    return true;
}
namespace {
using namespace std::string_literals;
using widgets::Click;
using ui::tr;
// Saved profiles hold these numbers up to the charts page.
enum Page { startPage, boatPage, gpsPage, chartsPage, installPage, readyPage, settingsPage };
// Names in the status trace, not on the screen.
constexpr const char *pageNames[] = {"Welcome", "Boat", "GPS antenna", "Charts", "Installation", "Ready", "Settings"};
std::string sizeText(uint64_t n) {
    if (n >= 1000 && n < 1000000)
        return std::format("{:.0f} KB", n / 1e3);
    if (n < 1000000)
        return std::format("{} B", n);
    return n < 1000000000 ? std::format("{:.0f} MB", n / 1e6) : std::format("{:.1f} GB", n / 1e9);
}
// Symbols of units are the same in every language here.
std::string timeText(std::chrono::seconds duration) {
    const auto seconds = duration.count();
    if (seconds < 60)
        return std::format("≈ {} s", std::max<long long>(5, (seconds + 4) / 5 * 5));
    const auto minutes = (seconds + 59) / 60;
    return minutes < 60 ? std::format("≈ {} min", minutes) : std::format("≈ {} h {} min", minutes / 60, minutes % 60);
}
std::string trimmed(double value, int digits) {
    auto s = std::format("{:.{}f}", value, digits);
    if (s.find('.') != s.npos) {
        s.erase(s.find_last_not_of('0') + 1);
        if (s.ends_with('.'))
            s.pop_back();
    }
    return s == "-0" ? "0" : s;
}
double parse(std::string s, double min = 0, double max = 1e6) {
    std::ranges::replace(s, ',', '.');
    double n{};
    auto end = s.data() + s.size();
    auto result = std::from_chars(s.data(), end, n);
    if (result.ec != std::errc{} || result.ptr != end || !std::isfinite(n) || n < min || n > max)
        throw std::invalid_argument("Check the value");
    return n;
}
// The viewer supplies a live chart camera. Setup can still search a
// point on the map without a running chart session.
struct Footprint {
    const api::PackInfo &pack;
    bool covers(GeoPoint point) const {
        if (pack.coverage.empty())
            return std::ranges::any_of(pack.bounds, [&](const auto &b) {
                return point.latitude >= b.south && point.latitude <= b.north &&
                       (b.west <= b.east ? point.longitude >= b.west && point.longitude <= b.east
                                        : point.longitude >= b.west || point.longitude <= b.east);
            });
        for (const auto& polygon : pack.coverage) {
            bool inside = false;
            for (const auto& ring : polygon) {
                if (ring.empty()) continue;
                auto a = ring.back();
                for (auto b : ring) {
                    if ((a.y > point.latitude) != (b.y > point.latitude) &&
                        point.longitude < a.x + (b.x - a.x) * (point.latitude - a.y) / (b.y - a.y))
                        inside = !inside;
                    a = b;
                }
            }
            if (inside) return true;
        }
        return false;
    }

    // A region can cross the date line. Test each split exterior in the
    // nearest projected world copy, never the union's longitude envelope.
    bool intersects(Bounds viewport) const {
        if (covers(toGeographic(viewport.center()))) return true;
        for (const auto& polygon : pack.coverage) {
            if (polygon.empty() || polygon.front().empty()) continue;
            auto previous = toProjected({polygon.front().back().x, polygon.front().back().y});
            for (const auto p : polygon.front()) {
                auto current = toProjected({p.x, p.y});
                Bounds edge;
                edge.include(previous);
                edge.include(current);
                const double shift = nearestWorldCopy(edge.center(), viewport.center().x).x - edge.center().x;
                edge.west += shift;
                edge.east += shift;
                if (edge.intersects(viewport)) return true;
                previous = current;
            }
        }
        return false;
    }
};
struct ViewerPacks {
    enum class Filter { all, viewport, center, boat };
    Filter filter{};
    bool minimize{};
    View camera{};
    Point size{};
    std::optional<GeoPoint> position;
    // The live profile of the host remembers the terms, not this panel's blank one.
    bool acceptedTerms{};
    std::function<void()> rememberTerms;
    bool matches(const api::PackInfo &p) const {
        switch (filter) {
        case Filter::viewport: return Footprint{p}.intersects(viewportBounds(camera, size));
        case Filter::center: return Footprint{p}.covers(toGeographic(camera.center));
        case Filter::boat: return position && Footprint{p}.covers(*position);
        default: return true;
        }
    }
};
struct Wizard : PackControls {
    // A page over the current one. It draws itself and may open another.
    struct Sheet {
        std::string title;
        std::function<void()> draw;
        bool document{}; // Its arrows turn pages. A cross leaves it.
    };
    // A number that is measured from one of two sides, such as bow or stern.
    struct Sides {
        std::string first, second;
        bool chosen{};
    };
    struct Press {
        widgets::PointerOwner owner;
        Point start, at;
        Bounds area;
    };

    ViewerPacks *viewer{};
    Profile &profile;
    Json &j;
    Json lastSaved;
    fs::path file;
    api::JobRequest original;
    Overrides flags;
    api::EngineOptions config;
    Installation jobs;
    int step, gpsFrom = boatPage;
    // Settings and the last page open one page at a time and return.
    bool quit{}, finished{}, single{}, recheck{}, wantReady{};
    bool forward = true, starboard = true, drag{}, confirmed{};
    std::string message;

    std::string title, buffer, before;
    bool numeric{}, shift{}, second{};
    std::optional<Sides> sides;
    std::function<void(std::string)> commit;
    std::function<void()> followUp;

    std::vector<Sheet> sheets;
    std::vector<int> pageBelow;
    std::optional<Press> pressed;
    Bounds boat{};

    std::set<std::string> selected, updating; // The cart, and the installed packs that are being updated.
    std::string region, search;
    std::vector<fs::path> media;
    Report inventory, catalogue;
    std::optional<Report> plan;
    std::function<void()> stopped; // Runs in place of the result of a stopped job.
    bool autoRelief{}, accepted{}, repair{}, remote{}, verified{}, verifying{}, disconnected{};
    bool published{}; // The catalogue came from the publisher and can hold updates.

    Wizard(Profile &p, fs::path f, const api::JobRequest &job, Overrides o, int start,
           ViewerPacks *host = nullptr, PackProcess process = {}, std::string_view agreement = {})
        : viewer(host), profile(p), j(p.data), file(std::move(f)), original(job), flags(o),
          jobs(std::move(process), agreement), step(start),
          repair(start == chartsPage && p.complete()) {
        auto v = p.vessel();
        forward = v.antennaForwardMeters.value_or(0) >= 0;
        starboard = v.antennaStarboardMeters.value_or(0) >= 0;
        selected = j["setup"].value("selected", std::set<std::string>{});
        selected.insert("world-shapes");
        autoRelief = j["setup"].value("autoRelief", false);
        refresh();
        if (step == chartsPage && !viewer)
            inspect();
    }
    void refresh() {
        auto job = original;
        profile.apply(job, flags);
        config = job.configuration;
        rtl = ui::language() == "ar" || ui::language() == "fa";
    }
    void checkpoint() {
        if (viewer || profile.complete())
            return;
        j["setup"]["step"] = std::min(step, int(chartsPage));
        j["setup"]["selected"] = selected;
        j["setup"]["autoRelief"] = autoRelief;
        // Preview, installation and verification share a restart point.
        // Don't sync the profile and its directory again for identical state.
        if (lastSaved != j) {
            profile.save(file);
            lastSaved = j;
        }
    }

    // --- Pages and sheets ---

    void open(std::string name, std::function<void()> draw, bool document = false) {
        pageBelow.push_back(page);
        sheets.push_back({std::move(name), std::move(draw), document});
        page = 0;
        focus = -1;
        message.clear();
    }
    void closeSheet() {
        if (sheets.empty())
            return;
        sheets.pop_back();
        page = pageBelow.back();
        pageBelow.pop_back();
        focus = -1;
        message.clear();
    }
    void closeSheets() {
        while (!sheets.empty())
            closeSheet();
    }
    void go(int n) {
        closeSheets();
        page = 0;
        step = n;
        focus = -1;
        message.clear();
        jobs.error.clear();
        if (n != boatPage && n != gpsPage)
            recheck = false;
        if (n == settingsPage)
            single = false;
        if (n == chartsPage) {
            verifying = false;
            inspect();
        }
        checkpoint();
    }
    void openGps(int from) {
        const bool again = recheck || from == readyPage;
        go(gpsPage);
        gpsFrom = from;
        recheck = again;
    }
    // The worker stops after the disk call that it is in. The page has to show
    // that from the first tap on.
    bool stopping() const { return jobs.task && jobs.task->get_stop_token().stop_requested(); }
    // Stop the running job and drop its result.
    void stopThen(std::function<void()> next) {
        stopped = std::move(next);
        jobs.task->request_stop();
    }
    void confirmStop(std::function<void()> next) {
        open(tr("Stop installation?"), [this, next] {
            row(tr("Keep installing"), [this] { closeSheet(); }, true, {}, "file-download-google", accent);
            row(tr("Stop and go back"), [this, next] {
                closeSheet();
                if (jobs.task)
                    stopThen(next);
                else
                    next();
            }, false, {}, "close-google", coral);
        });
    }
    // Any step can be opened from any other one.
    void visit(int target) {
        if (jobs.task) {
            auto again = [this, target] { visit(target); };
            if (step == installPage && !stopping())
                confirmStop(again);
            else
                stopThen(again);
            return;
        }
        if (target == chartsPage && step == chartsPage && remote) {
            region.clear();
            search.clear();
            page = 0;
        } else if (target != readyPage)
            go(target);
        else if (step != readyPage) {
            if (verified) {
                go(readyPage);
                return;
            }
            // The last page needs an installed basemap. Look for it first.
            go(chartsPage);
            wantReady = true;
        }
    }
    void leave() {
        if (profile.complete()) {
            profile = Profile::read(file);
            refresh();
            if (ready(config))
                finished = true;
        } else
            checkpoint();
        quit = true;
    }
    void back() {
        if (!sheets.empty()) {
            closeSheet();
            return;
        }
        switch (step) {
        case startPage:
            single ? go(settingsPage) : leave();
            return;
        case boatPage:
            go(single ? settingsPage : recheck ? readyPage : startPage);
            return;
        case gpsPage:
            go(gpsFrom);
            return;
        case chartsPage:
            if (!packBack()) {
                if (viewer)
                    quit = true;
                else
                    go(single ? settingsPage : boatPage);
            }
            return;
        case installPage:
        case readyPage:
            if (viewer && step == readyPage)
                quit = true;
            else
                go(chartsPage);
            return;
        default:
            leave();
        }
    }
    std::vector<Step> stages() {
        if (viewer || single || step == settingsPage)
            return {};
        const auto v = profile.vessel();
        const bool measured = v.lengthMeters || v.beamMeters || v.draftMeters || v.airDraftMeters;
        auto go = [this](int target) { return Click([this, target] { visit(target); }); };
        return {{"chart-national-language-proposal-2", step > startPage, go(startPage)},
                {typeIcon(), step > gpsPage || (step == gpsPage && measured), go(boatPage)},
                {"chart", verified, go(chartsPage)},
                {"check-google", step == readyPage, go(readyPage)}};
    }
    int stage() const {
        return step == startPage ? 0 : step <= gpsPage ? 1 : step <= installPage ? 2 : 3;
    }
    void head(const std::string &name, Click up, bool close = false) {
        header(name, std::move(up), close, stages(), stage());
    }
    // An error opens its full text. A note goes away with the next tap.
    void notices(bool failures = true) {
        if (failures && !jobs.error.empty()) {
            const double from = top;
            banner(tr(failureText()));
            press({left, from, right, top - 8}, [this] { failureDetails(); });
        } else if (!message.empty())
            banner(tr(message), message != "Verified" && message != "Installed" && message != "No updates available");
    }
    void failureDetails() {
        open(tr("Details"), [this] {
            Bounds body{left, top, right, bottom};
            prose(body, jobs.error, 16);
        });
    }
    // Pages of running text at a size that keeps its longest word whole.
    bool prose(Bounds body, const std::string &text, double size, bool rail = true) {
        const double pitch = size * 1.36;
        const int count = std::max(1, int((tall(body) - 8) / pitch));
        struct Line {
            std::string text;
            double letters{};
            bool heading{};
        };
        const auto wrap = [&](double width) {
            std::vector<Line> lines;
            for (auto part : text | std::views::split('\n')) {
                const std::string paragraph(part.begin(), part.end());
                // A link on a line of its own stays whole, in smaller letters where it has to.
                double letters = size;
                if (paragraph.size() < 80)
                    for (auto word : paragraph | std::views::split(' ')) {
                        const double length = textWidth(std::string(word.begin(), word.end()), size);
                        letters = std::min(letters, length > width ? size * (width - 4) / length : size);
                    }
                const bool heading = paragraph == "USER AGREEMENT" ||
                                     (paragraph.size() > 2 && paragraph[0] >= '1' && paragraph[0] <= '9' && paragraph[1] == '.');
                if (paragraph.empty())
                    lines.emplace_back();
                for (auto &line : fitText(paragraph, width, 1e6, letters, letters).lines)
                    if (!line.empty())
                        lines.push_back({line, letters, heading});
            }
            return lines;
        };
        auto lines = wrap(wide(body) - 8);
        if (rail && int(lines.size()) > count)
            lines = wrap(wide(body) - 58);
        const int total = int(lines.size());
        if (rail)
            scroller(body, total, count);
        else {
            pages = std::max(1, (total + count - 1) / count);
            page = std::clamp(page, 0, pages - 1);
        }
        const int first = page * count, last = std::min(total, first + count);
        double y = body.south + pitch / 2 + 4;
        for (int i = first; i < last; ++i, y += pitch) {
            const auto &[line, letters, heading] = lines[i];
            if (line.empty())
                continue;
            // Legal text keeps its own direction.
            paint.add(OverlayAnnotation{{body.west + 4, y}, line, true, wide(body) - 4},
                      {heading ? accent : ink, 0, 1, letters}, 6);
        }
        return last == total;
    }

    // --- Entering a value ---

    void edit(std::string name, std::string value, bool number, std::function<void(std::string)> done,
              std::optional<Sides> between = {}) {
        title = std::move(name);
        buffer = before = std::move(value);
        numeric = number;
        shift = !number && buffer.empty();
        sides = std::move(between);
        second = sides && sides->chosen;
        commit = std::move(done);
        followUp = {};
        focus = -1;
        message.clear();
        SDL_StartTextInput();
    }
    bool unchanged() const { return buffer == before; }
    void finishEdit(bool apply) {
        if (apply && (!unchanged() || (sides && sides->chosen != second))) {
            auto call = commit;
            call(buffer);
            checkpoint();
        }
        commit = {};
        sides.reset();
        SDL_StopTextInput();
        message.clear();
        focus = -1;
        if (auto next = std::exchange(followUp, nullptr); apply && next)
            next();
    }
    // Keep the exact stored value unless the digits on the screen changed.
    void measure(const std::string &name, const std::string &symbol, double conversion, std::optional<double> value,
                 std::function<void(std::optional<double>)> save, double least = 0, std::optional<Sides> between = {}) {
        edit(name + " (" + symbol + ")", value ? trimmed(*value / conversion, 3) : "", true,
             [this, conversion, value, save, least](const std::string &s) {
                 if (s.empty())
                     save({});
                 else
                     save(unchanged() && value ? value : parse(s, least) * conversion);
                 confirmed = false;
             }, std::move(between));
    }
    void erase() {
        if (buffer.empty())
            return;
        auto n = buffer.size() - 1;
        while (n && ((buffer[n] & 192) == 128))
            --n;
        buffer.resize(n);
    }
    void keyboard() {
        header(title, [this] { finishEdit(false); }, true);
        notices(false);
        Bounds body{left, top, right, h - 8};
        if (numeric && wide(body) > 560) {
            const double middle = (left + right) / 2;
            body.west = middle - 280;
            body.east = middle + 280;
        }
        const double entry = shallow() ? 44 : 60, gap = 6;
        Bounds field{body.west, body.south, body.east, body.south + entry};
        double y = field.north + gap;
        if (sides) {
            // Side by side with the value on a wide screen.
            Bounds both = field;
            if (split())
                field.east = body.center().x - gap / 2, both.west = field.east + gap;
            else {
                both = {body.west, y, body.east, y + 46};
                y = both.north + gap;
            }
            const double middle = both.center().x;
            for (bool other : {false, true}) {
                const Bounds half{other ? middle : both.west, both.south, other ? both.east : middle, both.north};
                paint.box(half, {accent, second == other ? accent : card, 1}, 1, 10);
                label(half, other ? sides->second : sides->first, 16, second == other ? bg : ink, true);
                press(half, [this, other] { second = other; });
            }
        }
        paint.box(field, {message.empty() ? accent : amber, card, 2}, 1, 10);
        // Show the end of a long entry, where the typing goes on.
        const double size = shallow() ? 24 : 30;
        std::string_view shown = buffer;
        while (textWidth(shown, size, true) > wide(field) - 40)
            do
                shown.remove_prefix(1);
            while (!shown.empty() && (shown.front() & 192) == 128);
        paint.add(OverlayAnnotation{{field.west + 14, field.center().y}, std::string(shown) + "│", true,
                                    wide(field) - 20, OverlayAnnotation::Style::bold}, {ink, 0, 1, size}, 6);

        const double height = h - 8 - y;
        auto key = [&](Bounds b, const std::string &text, Click click, bool quiet = false) {
            paint.box(b, {edge(), quiet ? blend(card, bg, 45) : card, 1}, 1, 10);
            label(b, text, numeric ? 26 : 21, ink, true);
            press(b, std::move(click));
        };
        auto symbol = [&](Bounds b, const char *name, unsigned tint, Click click) {
            paint.box(b, {edge(), blend(card, bg, 45), 1}, 1, 10);
            icon(b.center(), name, 26, tint);
            press(b, std::move(click));
        };
        auto type = [this](std::string s) { return Click([this, s] { buffer += s; }); };
        confirm = [this] { finishEdit(true); };
        if (numeric) {
            const double dx = (wide(body) + gap) / 4, dy = std::min(92., (height + gap) / 4);
            auto cell = [&](int column, int line, int columns = 1, int lines = 1) {
                const double x = body.west + column * dx, start = y + line * dy;
                return Bounds{x, start, x + columns * dx - gap, start + lines * dy - gap};
            };
            for (int i = 0; i < 9; ++i)
                key(cell(i % 3, i / 3), std::to_string(i + 1), type(std::to_string(i + 1)));
            key(cell(0, 3), ".", type("."));
            key(cell(1, 3), "0", type("0"));
            symbol(cell(2, 3), "delete", coral, [this] { buffer.clear(); });
            symbol(cell(3, 0, 1, 2), "backspace-google", ink, [this] { erase(); });
            primary(cell(3, 2, 1, 2), "OK", {}, confirm);
            return;
        }
        const double dx = (wide(body) + 4) / 10, dy = std::min(72., (height + 4) / 5);
        auto cell = [&](double column, int line, double columns = 1) {
            const double x = body.west + column * dx, start = y + line * dy;
            return Bounds{x, start, x + columns * dx - 4, start + dy - 4};
        };
        static constexpr std::string_view lines[] = {"1234567890", "qwertyuiop", "asdfghjkl", "zxcvbnm"};
        for (int line = 0; line < 4; ++line) {
            const double indent = line == 2 ? .5 : line == 3 ? 1.5 : 0;
            for (int i = 0; i < int(lines[line].size()); ++i) {
                std::string text(1, lines[line][i]);
                if (shift)
                    text[0] = char(std::toupper(static_cast<unsigned char>(text[0])));
                key(cell(indent + i, line), text, [this, text] {
                    buffer += text;
                    shift = false;
                });
            }
        }
        symbol(cell(0, 3, 1.5), "shift", shift ? accent : ink, [this] { shift = !shift; });
        symbol(cell(8.5, 3, 1.5), "backspace-google", ink, [this] { erase(); });
        key(cell(0, 4), "-", type("-"), true);
        key(cell(1, 4), ".", type("."), true);
        key(cell(2, 4, 5), "␣", type(" "));
        primary(cell(7, 4, 3), "OK", {}, confirm);
    }

    struct Choice {
        std::string name, icon{}, note{};
    };
    void choose(std::string name, std::vector<Choice> choices, std::function<void(std::string)> done,
                std::string current = {}, int across = 1) {
        open(std::move(name), [this, choices = std::move(choices), done, current, across] {
            auto pick = [&](const Choice &item) {
                return Click([this, done, value = item.name] {
                    closeSheet();
                    done(value);
                    checkpoint();
                });
            };
            if (across > 1 && !choices.front().icon.empty()) {
                grid({left, top, right, bottom}, int(choices.size()), split() ? across : 2, 84, 150, [&](Bounds b, int i) {
                    tile(b, choices[i].icon, sky, tr(choices[i].name), {}, pick(choices[i]), choices[i].name == current);
                });
                return;
            }
            for (auto &item : choices)
                row(tr(item.name), pick(item), item.name == current, item.note.empty() ? "" : tr(item.note), item.icon);
            list({left, top, right, bottom}, across > 1 ? split() ? across : 2 : 1);
        });
    }

    // --- Language and units ---

    double factor() const { return j.at("units").at("dimensions") == "ft" ? .3048 : 1; }
    std::string unit() const { return j.at("units").at("dimensions").get<std::string>(); }
    std::string meters(std::optional<double> v) const {
        return v ? trimmed(*v / factor(), 2) + " " + unit() : "+";
    }
    void customUnits() {
        open(tr("Units"), [this] {
            auto option = [this](std::string key, std::string name, std::string symbol, unsigned hue,
                                 std::vector<Choice> items) {
                auto current = j["units"].value(key, "");
                row(tr(name), [this, key, name, items, current] {
                    choose(tr(name), items, [this, key](auto v) { j["units"][key] = v; }, current);
                }, false, tr(current), symbol, hue);
            };
            option("dimensions", "Dimensions", "measure-google", amber, {{"m"}, {"ft"}});
            option("depth", "Depth", "depth", sky, {{"m"}, {"ft"}, {"fathoms"}});
            option("distance", "Distance", "arrow-bidirectional-horizontal", accent, {{"nm"}, {"km"}, {"mi"}});
            option("speed", "Speed", "speed", violet, {{"kn"}, {"km/h"}, {"mph"}});
            option("temperature", "Temperature", "#°", coral, {{"C"}, {"F"}});
            list({left, top, right, bottom}, split() ? 2 : 1);
        });
    }
    static const std::vector<std::pair<std::string, std::string>> &languages() {
        static const std::vector<std::pair<std::string, std::string>> known = {
            {"auto", "System"},   {"en", "English"},    {"es", "Español"},   {"fr", "Français"}, {"ru", "Русский"},
            {"de", "Deutsch"},    {"pt", "Português"},  {"it", "Italiano"},  {"nl", "Nederlands"}, {"nb", "Norsk"},
            {"sv", "Svenska"},    {"fi", "Suomi"},      {"ja", "日本語"},     {"ko", "한국어"},     {"pl", "Polski"},
            {"uk", "Українська"}, {"tr", "Türkçe"},     {"ar", "العربية"},    {"el", "Ελληνικά"}, {"zh", "中文"},
            {"fa", "فارسی"},       {"sr", "Српски"},     {"cs", "Čeština"},   {"ro", "Română"},   {"hu", "Magyar"}};
        return known;
    }
    static std::string languageName() {
        for (auto &[code, name] : languages())
            if (code == ui::language())
                return name;
        return "English";
    }
    void chooseLanguage() {
        open(tr("Language"), [this] {
            const auto saved = j["appearance"].value("language", "auto");
            for (auto &[code, name] : languages())
                row(code == "auto" ? tr(name) : name, [this, code] {
                    closeSheet();
                    j["appearance"]["language"] = code;
                    refresh();
                    checkpoint();
                }, code == saved);
            list({left, top, right, bottom}, std::clamp(int((right - left) / 160), 2, 5));
        });
    }

    void welcome() {
        head(tr(single ? "Units" : "Welcome aboard"), [this] { back(); }, !single);
        notices();
        reserve();
        const double height = bottom - top, gap = 10;
        const int across = split() ? 4 : 2, lines = 4 / across;
        const double bar = std::clamp(height * .22, 52., 78.);
        const double cards = std::min(lines * 132. + (lines - 1) * gap, height - bar - gap);
        double y = top;
        // The name of the product, where there is room to spare.
        if (const double spare = height - bar - cards - 2 * gap; spare >= 84) {
            const double side = std::min(92., spare - 16), middle = y + spare / 2;
            const double length = std::min(right - left - side - 20, textWidth("BBN Chartplotter", 28, true) + 8);
            const double from = (left + right - side - 16 - length) / 2;
            badge(mirror({from, middle - side / 2, from + side, middle + side / 2}).center(), side, typeIcon(), accent, true);
            label(mirror({from + side + 16, middle - side / 2, from + side + 16 + length, middle + side / 2}), "BBN Chartplotter", 28,
                  ink, true, true);
            y += spare + gap;
        }
        tile({left, y, right, y + bar}, "chart-national-language-proposal-2", sky, tr("Language"), languageName(),
             [this] { chooseLanguage(); });
        y += bar + gap;

        auto &units = j["units"];
        const bool custom = units.value("custom", false);
        const auto depth = units.value("depth", "m");
        const double dx = (right - left + gap) / across, dy = (cards + gap) / lines;
        struct Preset {
            const char *symbol, *dimensions, *depth;
            unsigned hue;
        };
        const Preset presets[] = {{"m", "m", "m", accent}, {"ft", "ft", "ft", amber}, {"fathoms", "ft", "fathoms", violet}};
        for (int i = 0; i < 4; ++i) {
            const double x = left + i % across * dx, start = y + i / across * dy;
            const Bounds b = mirror({x, start, x + dx - gap, start + dy - gap});
            const Bounds large{b.west, b.south + 6, b.east, b.center().y + 10}, small{b.west, large.north, b.east, b.north - 6};
            if (i == 3) {
                panel(b, custom);
                icon({large.center().x, large.center().y + 2}, "configure", 34, coral);
                label(small, tr("Custom"), 16, custom ? accent : ink, custom);
                press(b, [this] {
                    j["units"]["custom"] = true;
                    checkpoint();
                    customUnits();
                });
                continue;
            }
            const auto &preset = presets[i];
            const bool active = !custom && depth == preset.depth && unit() == preset.dimensions;
            panel(b, active);
            label(large, tr(preset.symbol), i == 2 ? 24 : 36, active ? accent : preset.hue, true);
            label(small, i == 2 ? "ft · NM · kn" : "NM · kn", 15, active ? accent : muted(), active);
            press(b, [this, preset] {
                j["units"] = Profile().data["units"];
                j["units"]["dimensions"] = preset.dimensions;
                j["units"]["depth"] = preset.depth;
                checkpoint();
            });
        }
        footer(single ? "OK" : tr("Next"), single ? "check-google" : "arrow-right-google", [this] { next(); });
    }

    // --- Boat ---

    static const std::vector<Choice> &boatTypes() {
        static const std::vector<Choice> types = {
            {"Sailing yacht", "ship-sailboat"},       {"Motor yacht", "ship-yacht"},      {"Catamaran", "bbn-catamaran"},
            {"Motorboat", "ship-highspeed"},          {"Fishing vessel", "ship-fishing"}, {"Commercial vessel", "ship-container"},
            {"Inland vessel", "ship-bulkcarrier"},    {"Other", "ship"}};
        return types;
    }
    std::string typeIcon() const {
        const auto it = std::ranges::find(boatTypes(), j.at("vessel").value("type", ""), &Choice::name);
        return it == boatTypes().end() ? "ship-sailboat" : it->icon;
    }
    void editName() {
        edit(tr("Name"), j["vessel"].value("name", ""), false, [this](auto s) {
            if (s.empty())
                j["vessel"].erase("name");
            else
                j["vessel"]["name"] = s;
        });
    }
    void editDimension(const std::string &key, const std::string &name) {
        std::optional<double> value;
        if (j["vessel"].contains(key))
            value = j["vessel"][key].get<double>();
        const bool span = key == "lengthMeters" || key == "beamMeters";
        measure(tr(name), unit(), factor(), value, [this, key](auto v) {
            if (v)
                j["vessel"][key] = *v;
            else
                j["vessel"].erase(key);
        }, span ? .0001 : 0);
    }
    void routingSettings() {
        open(tr("Routes"), [this] {
            const auto speed = j["units"].value("speed", "kn");
            const double knots = speed == "km/h" ? 1 / 1.852 : speed == "mph" ? 1 / 1.150779448 : 1;
            auto field = [&](std::string key, std::string name, std::string symbol, unsigned hue, double conversion,
                             std::string label, double least) {
                std::optional<double> value;
                if (j["routing"].contains(key))
                    value = j["routing"][key].get<double>();
                row(tr(name), [=, this] {
                    measure(tr(name), label, conversion, value, [this, key](auto v) {
                        if (v)
                            j["routing"][key] = *v;
                        else
                            j["routing"].erase(key);
                    }, least);
                }, false, value ? trimmed(*value / conversion, 2) + " " + label : "+", symbol, hue);
            };
            field("underKeelClearanceMeters", "Under-keel clearance", "depth", sky, factor(), unit(), 0);
            field("overheadClearanceMeters", "Overhead clearance", "altitude", amber, factor(), unit(), 0);
            field("cruisingSpeedKnots", "Cruising speed", "speed", accent, knots, speed, .0001);
            list({left, top, right, bottom});
        });
    }
    // An arrow with the number on it. The whole label opens the keypad.
    // At an edge of the picture (-1 or 1) a long name grows away from that edge.
    void dimension(Point c, const std::string &name, std::optional<double> value, unsigned hue, Click click,
                   int side = 0) {
        const double least = narrow() ? 92 : 108, height = 42;
        const double width = std::clamp(textWidth(name, 13) + 14, least, 150.);
        c.x -= side * (width - least) / 2;
        const Bounds b{c.x - width / 2, c.y - height / 2, c.x + width / 2, c.y + height / 2};
        paint.box(b, {value ? hue : amber, card, 1.5}, 5, 10);
        label({b.west, b.south + 2, b.east, b.south + 19}, name, 13, muted());
        label({b.west, b.south + 17, b.east, b.north - 1}, meters(value), 17, value ? ink : amber, true);
        press(b, std::move(click));
    }
    void arrow(Point start, Point end, unsigned tint, double thickness = 2) {
        stroke({start, end}, tint, thickness, 4);
        double length = std::hypot(end.x - start.x, end.y - start.y);
        if (length < 14)
            return;
        Point delta{(end.x - start.x) * 6 / length, (end.y - start.y) * 6 / length};
        for (Point tip : {start, end}) {
            stroke({{tip.x + delta.x - delta.y, tip.y + delta.y + delta.x}, tip,
                    {tip.x + delta.x + delta.y, tip.y + delta.y - delta.x}}, tint, thickness, 4);
            delta = {-delta.x, -delta.y};
        }
    }
    // The hull from above. Along runs from the stern to the bow, across from port to starboard.
    template <class At> void hullFromAbove(At at) {
        static constexpr std::pair<double, double> profile[] = {
            {0, .78}, {.2, .94}, {.42, 1}, {.6, .94}, {.76, .74}, {.88, .46}, {.96, .18}, {1, 0}};
        auto outline = [&](double inset) {
            std::vector<Point> points;
            for (auto [t, half] : profile)
                points.push_back(at(inset + t * (1 - 2.2 * inset), half * (1 - 3 * inset)));
            for (auto [t, half] : profile | std::views::reverse | std::views::drop(1))
                points.push_back(at(inset + t * (1 - 2.2 * inset), -half * (1 - 3 * inset)));
            return points;
        };
        shape(outline(0), ink, 3, accent, 2);
        shape(outline(.045), blend(card, ink, 26), 3);
        auto part = [&](double from, double to, double half, unsigned tint) {
            shape({at(from, -half), at(to, -half * .8), at(to, half * .8), at(from, half)}, tint, 3);
        };
        part(.09, .3, .5, blend(card, amber, 45));
        part(.38, .66, .52, blend(card, ink, 62));
        part(.6, .64, .4, sea);
    }
    void picture(Bounds area) {
        paint.box(area, {edge(), blend(bg, sky, 9), 1}, 1, 12);
        const auto v = profile.vessel();
        const double height = tall(area), band = height < 270 ? 44 : 50;
        const double upper = (height - band) * .64, waterline = area.south + upper * .66;
        const double sky0 = area.south + 12, keel = area.south + upper - 6;
        const double x0 = area.west + 34, x1 = area.east - 34;
        const double air = waterline - sky0, under = keel - waterline;
        const auto x = [&](double t) { return x0 + (x1 - x0) * t; };
        const auto type = j["vessel"].value("type", "");
        const bool sail = type.empty() || type == "Sailing yacht" || type == "Catamaran";
        paint.box({area.west + 1, waterline, area.east - 1, area.south + upper}, {0, sea, 0}, 1);
        paint.box({area.west + 1, waterline - 1, area.east - 1, waterline + 1}, {0, sky, 0}, 4);
        const unsigned dark = blend(card, ink, 45);
        if (sail) {
            stroke({{x(.52), waterline - .1 * air}, {x(.52), sky0}}, ink, 3, 2);
            shape({{x(.505), sky0 + .05 * air}, {x(.505), waterline - .24 * air}, {x(.13), waterline - .24 * air}},
                  blend(card, ink, 88), 2);
            shape({{x(.535), sky0 + .1 * air}, {x(.93), waterline - .24 * air}, {x(.535), waterline - .28 * air}}, coral, 2);
            shape({{x(.4), waterline + .2 * under}, {x(.6), waterline + .2 * under}, {x(.56), keel}, {x(.42), keel}}, dark, 2);
            shape({{x(.08), waterline}, {x(.13), waterline}, {x(.13), waterline + .75 * under}, {x(.09), waterline + .75 * under}},
                  dark, 2);
        } else {
            stroke({{x(.36), waterline - .7 * air}, {x(.36), sky0}}, ink, 3, 2);
            stroke({{x(.31), waterline - .86 * air}, {x(.41), waterline - .86 * air}}, ink, 3, 2);
            shape({{x(.24), waterline - .5 * air}, {x(.28), waterline - .72 * air}, {x(.48), waterline - .72 * air},
                   {x(.54), waterline - .5 * air}}, coral, 2);
            shape({{x(.12), waterline - .15 * air}, {x(.16), waterline - .5 * air}, {x(.6), waterline - .5 * air},
                   {x(.72), waterline - .15 * air}}, blend(card, ink, 88), 2);
            for (double t : {.22, .34, .46})
                paint.box({x(t), waterline - .42 * air, x(t + .08), waterline - .3 * air}, {0, sea, 0}, 3, 3);
            shape({{x(.1), waterline + .1 * under}, {x(.86), waterline + .1 * under}, {x(.7), keel}, {x(.14), keel}}, dark, 2);
        }
        shape({{x(0), waterline - .17 * air}, {x(.5), waterline - .13 * air}, {x(1), waterline - .24 * air},
               {x(.93), waterline + .06 * under}, {x(.78), waterline + .34 * under}, {x(.2), waterline + .34 * under},
               {x(.03), waterline + .04 * under}}, ink, 3, accent, 2);
        const double airAt = area.west + (narrow() ? 52 : 62), draftAt = area.east - (narrow() ? 52 : 62);
        arrow({airAt, sky0}, {airAt, waterline}, amber);
        arrow({draftAt, waterline}, {draftAt, keel + 4}, sky);
        dimension({airAt, sky0 + air * .42}, tr("Air draft"), v.airDraftMeters, amber,
                  [this] { editDimension("airDraftMeters", "Air draft"); }, -1);
        dimension({draftAt, waterline + std::max(under / 2, 20.) + 2}, tr("Boat draft"), v.draftMeters, sky,
                  [this] { editDimension("draftMeters", "Boat draft"); }, 1);

        const double line = area.south + upper + band / 2 + 1;
        arrow({x(0), line}, {x(1), line}, accent);
        dimension({x(.5), line}, tr("Length"), v.lengthMeters, accent,
                  [this] { editDimension("lengthMeters", "Length"); });

        const double middle = (area.south + upper + band + area.north) / 2;
        const double half = std::min((area.north - area.south - upper - band) / 2 - 8, (x1 - x0) * .19);
        hullFromAbove([&](double along, double across) { return Point{x(along), middle + across * half}; });
        arrow({x(.74), middle - half * .76}, {x(.74), middle + half * .76}, coral);
        dimension({x(.74), middle}, tr("Beam"), v.beamMeters, coral, [this] { editDimension("beamMeters", "Beam"); });
        // Put the antenna where it is on the deck.
        double along = .24, across = 0;
        const bool placed = v.antennaForwardMeters && v.antennaStarboardMeters;
        if (placed) {
            along = std::clamp(.5 + *v.antennaForwardMeters / v.lengthMeters.value_or(12), -.02, 1.02);
            across = std::clamp(*v.antennaStarboardMeters * 2 / v.beamMeters.value_or(4), -1.1, 1.1);
        }
        const Point at{x(along), middle + across * half};
        paint.box({at.x - 17, at.y - 17, at.x + 17, at.y + 17}, {placed ? bg : amber, placed ? amber : card, 2}, 5, 17);
        icon(at, "satellite-full", 22, placed ? bg : amber);
        press({area.west, area.south + upper + band, area.east, area.north}, [this] { openGps(boatPage); });
    }
    std::string antennaSummary() const {
        const auto v = profile.vessel();
        return v.antennaForwardMeters && v.antennaStarboardMeters ? "✓" : "+";
    }
    void boatPageView() {
        head(tr("My boat"), [this] { back(); });
        notices();
        reserve();
        const bool again = single || recheck;
        auto finish = [&] {
            footer(again ? "OK" : tr("Next"), again ? "check-google" : "arrow-right-google", [this] { next(); });
        };
        const double height = bottom - top;
        const bool two = !split() && height >= 430;
        const double tiles = two ? 158 : 80;
        const auto name = j["vessel"].value("name", ""), type = j["vessel"].value("type", "");
        const std::array<std::tuple<std::string, unsigned, std::string, std::string, Click>, 4> cells{{
            {typeIcon(), sky, tr("Type"), type.empty() ? "+" : tr(type), [this, type] {
                 choose(tr("Type"), boatTypes(), [this](auto v) { j["vessel"]["type"] = v; }, type, 4);
             }},
            {"edit-google", violet, tr("Name"), name.empty() ? "+" : name, [this] { editName(); }},
            {"satellite-full", amber, tr("GPS antenna"), antennaSummary(), [this] { openGps(boatPage); }},
            {"route", accent, tr("Routes"), "", [this] { routingSettings(); }}}};
        if (!split() && height - tiles - 8 < 190) {
            // No room for the picture. List its measurements instead.
            const auto v = profile.vessel();
            auto size = [&](const char *key, const char *label, std::optional<double> value, const char *symbol, unsigned hue) {
                row(tr(label), [this, key, label] { editDimension(key, label); }, false, meters(value), symbol, hue);
            };
            size("lengthMeters", "Length", v.lengthMeters, "arrow-bidirectional-horizontal", accent);
            size("beamMeters", "Beam", v.beamMeters, "arrow-bidirectional-horizontal", coral);
            size("draftMeters", "Boat draft", v.draftMeters, "depth", sky);
            size("airDraftMeters", "Air draft", v.airDraftMeters, "altitude", amber);
            for (auto &[symbol, hue, label, value, click] : cells)
                row(label, click, false, value, symbol, hue);
            list({left, top, right, bottom});
            finish();
            return;
        }
        auto [area, body] = panes(height < 280 ? .6 : .64, height - tiles - 8);
        picture(area);
        grid(body, 4, split() ? 1 : two ? 2 : 4, 44, 96, [&](Bounds b, int i) {
            const auto &[symbol, hue, label, value, click] = cells[i];
            if (!split() && !two) {
                panel(b);
                icon({b.center().x, b.south + 24}, symbol, 28, hue);
                this->label({b.west, b.south + 38, b.east, b.north - 2}, label, 13, muted());
                press(b, click);
            } else
                tile(b, symbol, hue, label, value, click);
        });
        finish();
    }

    // --- GPS antenna ---

    void move(Point p) {
        const auto v = profile.vessel();
        if (!v.lengthMeters || !v.beamMeters)
            return;
        const auto c = boat.center();
        const double reach = *v.lengthMeters * .7, side = *v.beamMeters * .9;
        double a = std::clamp((c.y - p.y) * *v.lengthMeters / (boat.north - boat.south), -reach, reach);
        double b = std::clamp((p.x - c.x) * *v.beamMeters / (boat.east - boat.west), -side, side);
        forward = a >= 0;
        starboard = b >= 0;
        confirmed = false;
        j["vessel"]["antennaForwardMeters"] = a;
        j["vessel"]["antennaStarboardMeters"] = b;
    }
    // The picture needs the size of the hull. Ask for what is missing.
    void askHull() {
        const auto v = profile.vessel();
        if (!v.lengthMeters) {
            editDimension("lengthMeters", "Length");
            followUp = [this] {
                if (!profile.vessel().beamMeters)
                    editDimension("beamMeters", "Beam");
            };
        } else
            editDimension("beamMeters", "Beam");
    }
    std::optional<double> antennaDistance(bool longitudinal) const {
        const auto v = profile.vessel();
        const auto value = longitudinal ? v.antennaForwardMeters : v.antennaStarboardMeters;
        if (!value)
            return {};
        if (longitudinal && v.lengthMeters)
            return *v.lengthMeters / 2 - (forward ? 1 : -1) * *value;
        return std::abs(*value);
    }
    void editAntenna(bool longitudinal) {
        const auto span = longitudinal ? profile.vessel().lengthMeters : std::nullopt;
        Sides between = !longitudinal ? Sides{tr("Port"), tr("Starboard"), starboard}
                        : span        ? Sides{tr("Bow"), tr("Stern"), !forward}
                                      : Sides{tr("Forward"), tr("Aft"), !forward};
        measure(tr("GPS antenna"), unit(), factor(), antennaDistance(longitudinal), [this, longitudinal, span](auto v) {
            auto &vessel = j["vessel"];
            const char *keys[] = {"antennaStarboardMeters", "antennaForwardMeters"};
            if (!v) {
                vessel.erase(keys[longitudinal]);
                return;
            }
            auto &positive = longitudinal ? forward : starboard;
            positive = longitudinal ? !second : second;
            vessel[keys[longitudinal]] = *v == 0 && !span ? 0. : offset(*v, positive, span);
            // Until told otherwise, the antenna is on the centerline or amidships.
            if (!vessel.contains(keys[!longitudinal]))
                vessel[keys[!longitudinal]] = 0.;
        }, 0, std::move(between));
    }
    void editElevation() {
        const auto height = profile.vessel().antennaElevationMeters;
        measure(tr("Antenna elevation"), unit(), factor(), height ? std::optional(std::abs(*height)) : std::nullopt,
                [this](auto v) {
                    if (v)
                        j["vessel"]["antennaElevationMeters"] = second && *v != 0 ? -*v : *v;
                    else
                        j["vessel"].erase("antennaElevationMeters");
                }, 0, Sides{tr("Above waterline"), tr("Below waterline"), height && *height < 0});
    }
    // The hull with a marker to drag.
    void deck(Bounds area, unsigned red, unsigned green) {
        const auto v = profile.vessel();
        paint.box(area, {edge(), sea, 1}, 1, 12);
        const Point c = area.center();
        const double l = tall(area) / 2 - (tall(area) < 220 ? 12 : 30), b = std::min(l * .42, wide(area) / 2 - 46);
        boat = {c.x - b, c.y - l, c.x + b, c.y + l};
        hullFromAbove([&](double along, double across) { return Point{c.x + across * b, c.y + l - along * 2 * l}; });
        stroke({{c.x, boat.south}, {c.x, boat.north}}, widgets::withAlpha(accent, 150), 1, 4);
        stroke({{boat.west, c.y}, {boat.east, c.y}}, widgets::withAlpha(accent, 150), 1, 4);
        label({area.west + 4, area.south + 4, boat.west - 4, area.south + 28}, tr("Port"), 14, red, true);
        label({boat.east + 4, area.south + 4, area.east - 4, area.south + 28}, tr("Starboard"), 14, green, true);
        if (tall(area) >= 220) {
            label({c.x - b, area.south, c.x + b, boat.south}, tr("Bow"), 14, ink, true);
            label({c.x - b, boat.north, c.x + b, area.north}, tr("Stern"), 14, ink, true);
        }
        Point at = c;
        const bool placed = v.antennaForwardMeters && v.antennaStarboardMeters;
        if (placed) {
            at.x += std::clamp(*v.antennaStarboardMeters * 2 / v.beamMeters.value_or(4), -1.8, 1.8) * b;
            at.y -= std::clamp(*v.antennaForwardMeters * 2 / v.lengthMeters.value_or(12), -1.15, 1.15) * l;
            arrow({at.x, forward ? boat.south : boat.north}, at, accent);
            if (std::abs(at.x - c.x) > 18)
                arrow({c.x, at.y}, at, starboard ? green : red);
        }
        const double r = 19;
        paint.box({at.x - r, at.y - r, at.x + r, at.y + r}, {placed ? bg : amber, placed ? amber : card, 2.5}, 5, r);
        icon(at, "satellite-full", 24, placed ? bg : amber);
        if (!v.lengthMeters || !v.beamMeters) {
            press(area, [this] { askHull(); });
            boat = {};
        }
    }
    void antenna() {
        head(tr("GPS antenna"), [this] { back(); });
        const auto v = profile.vessel();
        if (jobs.error.empty() && message.empty() && outside(v))
            banner(tr("Outside vessel dimensions"));
        notices();
        reserve();
        const double height = bottom - top;
        const bool two = !split() && height >= 400;
        // A very small window has no room for the hull. The distances remain.
        const bool drawn = split() || height - 120 >= 110;
        auto [area, body] = panes(.44, height - (two ? 176 : 112));
        if (!drawn)
            body = {left, top, right, bottom};
        const unsigned red = coral, green = bg == color(32, 14, 21) ? accent : color(92, 214, 128);
        if (drawn)
            deck(area, red, green);

        const std::string sideName = tr(starboard ? "Starboard" : "Port");
        const std::string endName = tr(v.lengthMeters ? (forward ? "Bow" : "Stern") : (forward ? "Forward" : "Aft"));
        const auto elevation = v.antennaElevationMeters;
        const auto signedHeight = (elevation && *elevation > 0 ? "+"s : ""s) + meters(elevation);
        struct Cell {
            const char *icon;
            unsigned hue;
            std::string name, value;
            Click click;
        };
        const Cell cells[] = {
            {"arrow-bidirectional-vertical", accent, endName, meters(antennaDistance(true)), [this] { editAntenna(true); }},
            {"arrow-bidirectional-horizontal", starboard ? green : red, sideName, meters(antennaDistance(false)),
             [this] { editAntenna(false); }},
            {"altitude", violet, tr("Elevation"), signedHeight, [this] { editElevation(); }}};
        auto center = [this] {
            j["vessel"]["antennaForwardMeters"] = 0.;
            j["vessel"]["antennaStarboardMeters"] = 0.;
            forward = starboard = true;
            checkpoint();
        };
        auto clear = [this] {
            j["vessel"].erase("antennaForwardMeters");
            j["vessel"].erase("antennaStarboardMeters");
            checkpoint();
        };
        const double gap = 8, tools = split() ? std::min(64., tall(body) * .24) : 48;
        const Bounds upper{body.west, body.south, body.east, body.north - tools - gap};
        grid(upper, 3, split() ? 1 : 3, 40, two ? 120 : 92, [&](Bounds b, int i) {
            tile(b, cells[i].icon, cells[i].hue, cells[i].name, cells[i].value, cells[i].click);
        });
        const double middle = body.center().x, line = split() ? std::min(upper.north, body.south + 3 * 100) + gap : upper.north + gap;
        auto action = [&](Bounds b, const char *symbol, unsigned hue, const std::string &name, Click click) {
            panel(b);
            const double y = b.center().y;
            icon({b.west + 24, y}, symbol, 24, hue);
            label({b.west + 40, b.south, b.east - 6, b.north}, name, 16);
            press(b, std::move(click));
        };
        action({body.west, line, middle - gap / 2, line + tools}, "center-iec", accent, tr("Center"), center);
        action({middle + gap / 2, line, body.east, line + tools}, "delete", coral, tr("Clear"), clear);
        footer("OK", "check-google", [this] { next(); });
    }

    // --- Charts ---

    bool hasBase() const {
        return std::ranges::any_of(inventory.packs, [](auto &p) { return p.id == "world-shapes" && !p.outdated; });
    }
    bool includesBase() const {
        return hasBase() ||
               (plan && std::ranges::any_of(plan->packs, [](const auto &p) { return p.id == "world-shapes"; }));
    }
    static bool chartPack(const api::PackInfo &p) { return p.type == "vector" || p.type == "virtual"; }
    static std::string chartName(const api::PackInfo &p) {
        if (p.id == "world-shapes" || p.id == "world-3d" || p.id == "tides-currents")
            return ui::packLabel(p.id, tr(localPackLabel(p.id)));
        auto name = packName(p);
        if (p.type == "terrain" && !name.starts_with("World 3D")) {
            if (name.ends_with(" 3D"))
                name.resize(name.size() - 3);
            return "3D · " + tr(name);
        }
        return tr(name);
    }
    static std::string idLabel(std::string id) { return ui::packLabel(id, tr(localPackLabel(id))); }
    std::string nameOf(const std::string &id) const {
        for (auto report : {plan ? &*plan : nullptr, &catalogue, &inventory})
            if (report)
                for (auto &p : report->packs)
                    if (p.id == id)
                        return chartName(p);
        return idLabel(id);
    }
    static const char *packIcon(const std::string &id, const std::string &type) {
        return id == "world-shapes"                         ? "chart-national-language-proposal-2"
               : type == "terrain" || id.ends_with("-3d")   ? "#3D"
               : type == "hydro" || id == "tides-currents"  ? "tide"
                                                            : "chart";
    }
    unsigned packHue(const std::string &icon) const {
        return icon == "#3D" ? violet : icon == "tide" ? sky : icon == "chart" ? amber : accent;
    }

    void inspect(fs::path dropped = {}) {
        plan.reset();
        catalogue = {};
        region.clear();
        search.clear();
        inventory = {};
        remote = published = wantReady = false;
        media.clear();
        updating.clear();
        refresh();
        std::error_code ec;
        disconnected = repair && !fs::is_directory(directory(config), ec);
        if (disconnected) {
            message = "Reconnect storage or choose a folder";
            return;
        }
        jobs.start(config, {}, [this, dropped = std::move(dropped)](auto &report) {
            inventory = catalogue = report;
            if (!dropped.empty()) {
                media = {dropped};
                preview();
                return;
            }
            if (std::exchange(wantReady, false)) {
                if (hasBase()) {
                    verify();
                    return;
                }
                message = "World basemap required";
            }
            // The first run has nothing to manage yet. Go straight to the choice.
            const bool first = !viewer && !repair && !profile.complete();
            if (!config.network.offline && (first || (viewer && viewer->filter != ViewerPacks::Filter::all)))
                catalogueRequest();
        });
    }
    void loadCatalogue(std::function<void()> then) {
        media.clear();
        plan.reset();
        Request available;
        available.action = Action::available;
        jobs.start(config, available, [this, then = std::move(then)](auto &r) {
            catalogue = r;
            published = true;
            page = 0;
            then();
        });
    }
    void catalogueRequest() {
        loadCatalogue([this] { remote = true; });
    }

    // Installed packs that have a newer revision in the published catalogue.
    Updates updates() const { return published ? Updates(catalogue) : Updates{}; }
    void checkUpdates() {
        loadCatalogue([this] {
            if (updates().ids.empty())
                message = "No updates available";
        });
    }
    // Replace installed packs with their published revisions. The cart stays as it is.
    void update(std::set<std::string> ids, bool reload = false) {
        closeSheets();
        if (!published || reload) {
            loadCatalogue([this, ids = std::move(ids)]() mutable {
                const auto offered = updates().ids;
                std::erase_if(ids, [&](const auto &id) { return !offered.contains(id); });
                if (ids.empty()) {
                    updating.clear();
                    message = "No updates available";
                } else
                    update(std::move(ids));
            });
            return;
        }
        media.clear();
        updating = std::move(ids);
        preview();
    }
    bool renewing() const { return media.empty() && !updating.empty(); }
    // Return to the page that the update started from, with the new revisions.
    void finishUpdate() {
        jobs.start(config, {}, [this](auto &report) {
            inventory = report;
            catalogue.availableBytes = report.availableBytes;
            for (auto &p : catalogue.packs) {
                const auto now = std::ranges::find(report.packs, p.id, &api::PackInfo::id);
                if (now == report.packs.end())
                    continue;
                p.installedRevision = now->installedRevision;
                p.outdated = now->outdated;
                p.installedExpired = now->installedExpired;
                if (packCurrent(p))
                    p.remainingBytes = 0;
            }
            updating.clear();
            plan.reset();
            closeSheets();
            step = chartsPage;
            page = 0;
            focus = -1;
            message = "Installed";
        });
    }
    Request request() const {
        Request r;
        if (!media.empty()) {
            r.action = Action::installMedia;
            r.media = media;
            r.shapes = !hasBase();
            r.matchingTerrain = autoRelief;
        } else {
            r.action = Action::install;
            if (renewing())
                r.ids.assign(updating.begin(), updating.end());
            else
                r.ids = Cart(catalogue, selected, autoRelief).requestIds();
            r.catalogue = catalogue.catalogue;
        }
        if (plan)
            r.catalogue = plan->catalogue;
        r.ensurePortrayal = r.pruneReplaced = true;
        r.acceptNoaaAgreement = consent();
        return r;
    }
    // Check sizes and terms first. Nothing is written until they are settled.
    void preview() {
        plan.reset();
        auto r = request();
        r.preview = true;
        jobs.start(config, r, [this](auto &result) {
            plan = result;
            page = 0;
            if (media.empty())
                approve();
        });
    }
    void download() {
        media.clear();
        updating.clear();
        Cart cart(catalogue, selected, autoRelief);
        if (!cart.unavailable.empty()) {
            if (sheets.empty())
                selection();
            message = "Remove unavailable charts or reload the catalogue";
            return;
        }
        checkpoint();
        if (cart.requestIds().empty())
            proceed();
        else
            preview();
    }
    void approve() {
        if (!fitsStorage(*plan)) {
            if (media.empty() && sheets.empty() && !renewing())
                selection();
            message = "Not enough space. Remove packs or change drive.";
            return;
        }
        if (plan->requiresNoaaAgreement && !consent())
            terms([this] { install(); });
        else
            install();
    }
    void install() {
        verifying = false;
        verified = verified && renewing(); // Updates keep a checked basemap or check the new one.
        auto r = request();
        go(installPage);
        jobs.start(config, r, [this](const Report &result) {
            if (renewing()) {
                finishUpdate();
                return;
            }
            // A newly activated map passed content, database, symbol and
            // storage checks in this operation. Recheck pre-existing maps.
            if (viewer || std::ranges::find(result.activated, "world-shapes") != result.activated.end())
                reviewInventory();
            else
                verify();
        });
    }
    void verify() {
        go(installPage);
        verifying = true;
        jobs.start(config, verifyBase(), [this](auto &) { reviewInventory(); });
    }
    void reviewInventory() {
        jobs.start(config, {}, [this](auto &report) {
            inventory = report;
            if (viewer) {
                selected = {"world-shapes"};
                viewer->filter = ViewerPacks::Filter::all;
            }
            if (!hasBase()) {
                message = "World basemap required";
                return;
            }
            // The catalogue still describes the time before the installation.
            catalogue = report;
            updating.clear();
            remote = published = false;
            verified = true;
            go(single ? settingsPage : readyPage);
        });
    }
    // Nothing left to download.
    void proceed() {
        if (viewer)
            quit = true;
        else if (single)
            go(settingsPage);
        else if (verified)
            go(readyPage);
        else
            verify();
    }
    void removePacks(std::string id) {
        choose(tr("Confirm removal"), {{"Remove", "delete"}}, [this, id](auto) {
            Request r;
            r.action = Action::remove;
            r.ids = {id};
            selected.erase(id);
            selected.insert("world-shapes");
            verified = false;
            closeSheets();
            jobs.start(config, r, [this](auto &) { inspect(); });
        });
    }

    // Acceptance covers the terms as they read today. New terms ask again.
    bool consent() const {
        return accepted || (viewer ? viewer->acceptedTerms : profile.acceptedNoaa(jobs.agreement()));
    }
    void accept() {
        accepted = true;
        if (viewer) {
            viewer->acceptedTerms = true;
            if (viewer->rememberTerms)
                viewer->rememberTerms();
            return;
        }
        profile.acceptNoaa(jobs.agreement());
        // Keep it even if the other settings on these pages are abandoned.
        if (!file.empty())
            Profile::rememberNoaa(file, jobs.agreement());
    }
    void terms(std::function<void()> next = {}) {
        open(tr("Read NOAA terms"), [this, next] {
            reserve();
            const bool last = prose({left, top, right, bottom}, jobs.agreement(), 15, split());
            const bool back = !split() && page > 0;
            Bounds rest;
            if (!last)
                rest = footer(tr("Next"), "arrow-right-google", [this] { turn(1); }, back ? 72 : 0);
            else if (consent())
                rest = footer("OK", "check-google", [this] { closeSheet(); }, back ? 72 : 0);
            else
                rest = footer(tr("I accept the NOAA ENC terms"), "check-google", [this, next] {
                    accept();
                    closeSheet();
                    if (next)
                        next();
                }, back ? 72 : 0);
            if (back)
                iconButton(rest, rtl ? "arrow-right-google" : "arrow-left-google", ink, [this] { turn(-1); });
        }, true);
    }

    void selectionChanged() {
        plan.reset();
        checkpoint();
    }
    void toggle(const std::string &id) {
        togglePack(selected, id);
        selectionChanged();
    }
    bool packBack() {
        if (plan && !media.empty()) {
            plan.reset();
            media.clear();
        } else if (!region.empty() || !search.empty()) {
            region.clear();
            search.clear();
        } else if (viewer && viewer->filter != ViewerPacks::Filter::all)
            viewer->filter = ViewerPacks::Filter::all;
        else if (remote && (viewer || repair || single || profile.complete()))
            remote = false;
        else
            return false;
        plan.reset();
        page = 0;
        focus = -1;
        jobs.error.clear();
        message.clear();
        return true;
    }

    void browse(fs::path dir, bool importing, bool showHidden = false) {
        std::error_code ec;
        const bool locations = dir.empty();
        std::vector<fs::path> folders;
        std::map<std::string, fs::path> files;
        bool hidden = false;
        if (!locations) {
            dir = fs::absolute(dir);
            for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
                auto p = it->path();
                std::error_code status;
                if (it->is_directory(status)) {
                    if (!showHidden && utf8(p.filename()).starts_with('.'))
                        hidden = true;
                    else
                        folders.push_back(p);
                } else if (importing && !status && utf8(p).ends_with(".manifest.json"))
                    files.emplace(utf8(p.stem().stem()), p);
            }
            std::ranges::sort(folders);
        }
        auto name = locations ? tr(importing ? "Import from files" : "Storage")
                              : dir.has_filename() ? utf8(dir.filename()) : utf8(dir);
        open(name, [this, dir, importing, locations, hidden, ec, folders = std::move(folders), files = std::move(files)] {
            auto select = [this, importing](fs::path p) {
                closeSheets();
                if (importing) {
                    updating.clear();
                    media = {p};
                    preview();
                } else {
                    j["storage"]["packDirectory"] = utf8(p);
                    repair = verified = false;
                    inspect();
                    checkpoint();
                }
            };
            auto folder = [&](const std::string &label, fs::path p, const char *symbol = "bbn-folder", bool all = false) {
                row(label, [this, p, importing, all] { browse(p, importing, all); }, false, {}, symbol, amber);
            };
            if (locations) {
#ifdef _WIN32
                auto home = _wgetenv(L"USERPROFILE");
#else
                auto home = std::getenv("HOME");
#endif
                if (home && *home)
                    folder(tr("Home folder"), home, "home");
#ifdef _WIN32
                for (char drive = 'A'; drive <= 'Z'; ++drive) {
                    fs::path root = std::string(1, drive) + ":/";
                    std::error_code missing;
                    if (fs::is_directory(root, missing))
                        folder(utf8(root), root, "database");
                }
#else
                folder(tr("External drives"), "/media", "usb-stick");
                folder(tr("Other folders"), "/", "database");
#endif
            } else if (ec)
                row(tr("Cannot read this folder"));
            else {
                if (!importing)
                    row(tr("Use this folder"), [select, dir] { select(dir); }, true, {}, "check-google", accent);
                else if (files.size() > 1)
                    row(tr("All charts in this folder"), [select, dir] { select(dir); }, true, {}, "chart-layers", accent);
                else if (files.empty() && folders.empty())
                    row(tr("No charts in this folder"));
                for (auto &[id, p] : files)
                    row(idLabel(id), [select, p] { select(p); }, false, {}, packIcon(id, {}), sky);
                for (auto &p : folders)
                    folder(utf8(p.filename()), p);
                if (hidden)
                    folder(tr("Show hidden folders"), dir, "bbn-folder", true);
            }
            list({left, top, right, bottom}, split() ? 2 : 1);
        });
    }
    void networkSheet() {
        open(tr("Network"), [this] {
            // The command line decides for this session. The saved choice stays editable.
            if (flags.network)
                row(config.network.offline ? "--offline" : config.network.packsOnly ? "--packs-only" : "--online", {},
                    false, "✓", "configure", muted());
            const auto mode = j["network"].value("mode", "");
            auto option = [&](std::string name, std::string key, std::string detail, const char *symbol, unsigned hue) {
                row(tr(name), [this, key] {
                    closeSheets();
                    j["network"]["mode"] = key;
                    refresh();
                    checkpoint();
                    if (step == chartsPage)
                        inspect();
                }, mode == key, tr(detail), symbol, hue);
            };
            option("Packs only", "packs-only", "Download packs for offline use", "file-download-google", accent);
            option("Online", "online", "Allow live downloads", "wifi2-google", sky);
            option("Offline", "offline", "Use installed charts only", "wifi2-off-google", amber);
            list({left, top, right, bottom});
        });
    }
    std::string networkMode() const {
        const auto &net = config.network;
        return net.offline ? "Offline" : net.packsOnly ? "Packs only" : "Online";
    }
    const char *networkIcon() const {
        return config.network.offline ? "wifi2-off-google" : config.network.packsOnly ? "file-download-google" : "wifi2-google";
    }
    void storageRow() {
        const auto name = config.storage.packDirectory.empty() ? tr("Default folder") : utf8(directory(config).filename());
        row(tr("Storage"), flags.directory ? Click{} : Click([this] { browse({}, false); }), false, name, "database", coral);
    }
    void options() {
        open(tr("Settings"), [this] {
            storageRow();
            row(tr("Network"), [this] { networkSheet(); }, false, tr(networkMode()), networkIcon(), sky);
            row(tr("Import from files"), [this] { browse({}, true); }, false, {}, "usb-stick", amber);
            if (!jobs.agreement().empty())
                row(tr("Read NOAA terms"), [this] { terms(); }, false, consent() ? "✓" : "", "info", violet);
            list({left, top, right, bottom}, split() ? 2 : 1);
        });
    }

    // What is on this device, and the ways to add to it.
    void library() {
        head(tr("Charts"), [this] { back(); }, viewer != nullptr);
        notices();
        reserve();
        const bool online = !config.network.offline;
        const int across = split() ? 2 : 1;
        if (disconnected) {
            row(tr("Reconnect and check storage"), [this] { inspect(); }, true, {}, "refresh-google", accent);
            if (!flags.directory)
                row(tr("Choose another folder"), [this] { browse({}, false); }, false, {}, "bbn-folder", amber);
            list({left, top, right, bottom}, across);
            footer(tr("Retry"), "refresh-google", [this] { inspect(); });
            return;
        }
        const bool base = hasBase();
        const auto news = updates();
        if (online && !news.ids.empty())
            row(tr("Update all"), [this] { updateAll(); }, base, updateSize(news), "refresh-google", amber);
        if (online)
            row(tr("Browse catalogue"), [this] { catalogueRequest(); }, !base, {}, "chart-search", accent);
        if (online && news.ids.empty() && !inventory.packs.empty())
            row(tr("Check for updates"), [this] { checkUpdates(); }, false, {}, "refresh-google", sky);
        row(tr("Import from files"), [this] { browse({}, true); }, !online && !base, {}, "usb-stick", amber);
        if (!viewer) {
            storageRow();
            row(tr("Network"), [this] { networkSheet(); }, false, tr(networkMode()), networkIcon(), sky);
        }
        if (repair)
            row(tr("Repair installation"), [this] { inspect(); }, false, {}, "refresh-google", violet);
        // What needs attention comes first.
        const auto old = [&](const api::PackInfo &p) { return p.outdated || p.installedExpired || news.ids.contains(p.id); };
        for (bool update : {true, false})
            for (auto &p : inventory.packs)
                if (old(p) == update && (p.id != "world-shapes" || repair || update)) {
                    const auto symbol = packIcon(p.id, p.type);
                    row(chartName(p), [this, id = p.id] { details(id); }, false,
                        !update ? "✓" : published && !news.ids.contains(p.id) ? tr("Unavailable") : tr("Update"), symbol,
                        packHue(symbol));
                }
        list({left, top, right, bottom}, across);
        if (viewer)
            footer(tr("Close"), "check-google", [this] { quit = true; });
        else if (!base && !online)
            footer(tr("Import from files"), "usb-stick", [this] { browse({}, true); });
        else if (!base)
            footer(tr(jobs.error.empty() ? "Browse catalogue" : "Retry"), jobs.error.empty() ? "chart-search" : "refresh-google",
                   [this] { catalogueRequest(); });
        else
            footer(single ? "OK" : tr("Next"), single ? "check-google" : "arrow-right-google", [this] { proceed(); });
    }

    struct Region {
        std::string key;
        std::vector<const api::PackInfo *> charts;
    };
    // Terrain that belongs to a chart comes and goes with it. List only the rest.
    std::vector<Region> regions() const {
        std::set<std::string> linked;
        for (auto &p : catalogue.packs)
            if (!p.terrain.empty())
                linked.insert(p.terrain);
        std::vector<Region> result;
        for (auto &p : catalogue.packs) {
            if (p.id == "world-shapes" || p.id == "tides-currents" || (p.type == "terrain" && linked.contains(p.id)))
                continue;
            const auto key = packRegionKey(p);
            auto it = std::ranges::find(result, key, &Region::key);
            if (it == result.end())
                it = result.insert(result.end(), {key, {}});
            it->charts.push_back(&p);
        }
        std::ranges::stable_sort(result, std::greater{}, [](const Region &r) { return r.charts.size(); });
        return result;
    }
    bool chosen(const api::PackInfo &p, const Cart &cart) const { return cart.ids.contains(p.id) || packCurrent(p); }

    static std::string updateSize(const Updates &news) {
        return news.downloadBytes ? (news.estimated ? "≈ " : "") + sizeText(news.downloadBytes) : "";
    }
    void updateAll() { update(updates().ids); }

    // In Arabic and Persian a mark keeps the number in front of its unit.
    std::string downloadLabel(const Cart &cart) const {
        auto text = tr("Download");
        if (cart.downloadBytes)
            text += (cart.estimated ? " ≈ " : " ") + std::string(rtl ? "\u200e" : "") + sizeText(cart.downloadBytes);
        return text;
    }
    // The size of the download, and what is in it.
    void chartsFooter(const Cart &cart) {
        std::string text = viewer ? tr("Close") : single ? "OK" : tr("Next"), symbol = viewer || single ? "check-google" : "arrow-right-google";
        Click action = [this] { proceed(); };
        if (cart.pending || !cart.unavailable.empty()) {
            text = downloadLabel(cart);
            symbol = "file-download-google";
            action = [this] { download(); };
        }
        const auto rest = footer(text, symbol, std::move(action), split() ? 0 : 76);
        const auto count = std::to_string(cart.ids.size());
        if (split()) {
            tile(rest, "chart-layers", sky, tr("Selected charts"), count, [this] { selection(); });
            return;
        }
        iconButton(rest, "chart-layers", sky, [this] { selection(); });
        const Point c{rtl ? rest.west + 14 : rest.east - 14, rest.south + 13};
        paint.box({c.x - 11, c.y - 11, c.x + 11, c.y + 11}, {0, accent, 0}, 7, 11);
        paint.add(OverlayAnnotation{c, count, false, 24, OverlayAnnotation::Style::bold}, {bg, 0, 1, 14}, 8);
    }
    // The symbols alone say it where there is no room for words.
    void switches(Bounds b, const Cart &cart, bool symbols) {
        const auto tides = cart.find("tides-currents");
        const double middle = b.center().x;
        auto half = [&](bool other) {
            return !tides ? b : other ? Bounds{middle + 4, b.south, b.east, b.north} : Bounds{b.west, b.south, middle - 4, b.north};
        };
        switchTile(half(rtl), symbols ? "#3D" : "", violet, symbols ? "" : tr("3D relief"), autoRelief, [this] {
            autoRelief = !autoRelief;
            selectionChanged();
        });
        if (tides) {
            const bool installed = packCurrent(*tides);
            switchTile(half(!rtl), "tide", sky, symbols ? "" : tr("Tides and currents"), chosen(*tides, cart),
                       [this, installed] {
                           if (installed)
                               details("tides-currents");
                           else
                               toggle("tides-currents");
                       });
        }
    }
    void regionTile(Bounds b, const Region &r, const Cart &cart) {
        const auto count = std::ranges::count_if(r.charts, [&](auto p) { return chosen(*p, cart); });
        const double strip = std::clamp(tall(b) * .3, 26., 36.);
        panel(b, count > 0);
        WorldMap world({b.west + 3, b.south + 3, b.east - 3, b.north - strip}, regionExtent(r.key, r.charts));
        world.land(*this);
        for (auto p : r.charts) {
            const bool on = chosen(*p, cart);
            world.coverage(*this, *p, on ? accent : widgets::withAlpha(coral, 170), on ? 120 : 0, 1);
        }
        const double side = narrow() ? 26 : 34;
        const Bounds text{b.west + 6, b.north - strip, b.east - side - 4, b.north};
        const Bounds number{b.east - side - 2, b.north - strip, b.east - 4, b.north};
        auto flip = [&](Bounds area) {
            return rtl ? Bounds{b.west + b.east - area.east, area.south, b.west + b.east - area.west, area.north} : area;
        };
        label(flip(text), tr(ui::packLabel(r.key, r.key)), 16, count ? accent : ink, true, true);
        if (count)
            mark(flip(number).center(), true, accent);
        else
            label(flip(number), std::to_string(r.charts.size()), 15, muted());
        press(b, [this, key = r.key] {
            region = key;
            page = 0;
        });
    }
    void regionPage(const Cart &cart) {
        head(tr("Charts"), [this] { back(); });
        notices();
        reserve();
        const double gap = 8, height = 46;
        auto searchFor = [this] {
            edit(tr("Search"), search, false, [this](auto s) {
                search = widgets::foldCase(s);
                page = 0;
            });
        };
        const double side = 48;
        iconButton(mirror({left, top, left + side, top + height}), "search", sky, searchFor);
        switches(mirror({left + side + gap, top, right - (viewer ? 0 : side + gap), top + height}), cart, narrow());
        if (!viewer)
            iconButton(mirror({right - side, top, right, top + height}), "settings-iec", ink, [this] { options(); });
        top += height + gap;
        if (viewer) {
            static constexpr std::pair<const char *, const char *> filters[] = {
                {"Current view", "screen-full-google"}, {"Center", "center-iec"}, {"Boat", "ship"}};
            // Without a position there are no charts to find around the boat.
            const int count = viewer->position ? 3 : 2;
            const double dx = (right - left + gap) / count;
            for (int i = 0; i < count; ++i) {
                const Bounds b = mirror({left + i * dx, top, left + (i + 1) * dx - gap, top + height});
                panel(b);
                const double lead = wide(b) >= 130 ? 40 : 0;
                if (lead)
                    icon({b.west + 24, b.center().y}, filters[i].second, 24, amber);
                label({b.west + lead, b.south, b.east - 4, b.north}, tr(filters[i].first), 16);
                press(b, [this, i] {
                    viewer->filter = ViewerPacks::Filter(i + 1);
                    page = 0;
                });
            }
            top += height + gap;
        }
        const auto all = regions();
        const auto news = updates();
        const int first = news.ids.empty() ? 0 : 1, extra = first + (viewer ? 0 : 1);
        const int across = std::clamp(int((right - left) / 220), 2, 4);
        grid({left, top, right, bottom}, int(all.size()) + extra, across, 84, 190, [&](Bounds b, int i) {
            if (i < first)
                tile(b, "refresh-google", amber, tr("Update all"), updateSize(news), [this] { updateAll(); });
            else if (i - first < int(all.size()))
                regionTile(b, all[i - first], cart);
            else
                tile(b, "usb-stick", amber, tr("Import from files"), {}, [this] { browse({}, true); });
        });
        chartsFooter(cart);
    }

    void product(Bounds b, const api::PackInfo &p, const Cart &cart, int number) {
        const bool installed = packCurrent(p), picked = cart.ids.contains(p.id) && !installed;
        const bool update = !installed && !p.installedRevision.empty(), offered = packAvailable(p);
        panel(b, picked);
        const double y = b.center().y;
        const Bounds info{rtl ? b.west : b.east - 46, b.south, rtl ? b.west + 46 : b.east, b.north};
        icon(info.center(), "info", 24, sky);
        press(info, [this, id = p.id] { details(id); });
        const Point c{rtl ? b.east - 26 : b.west + 26, y};
        mark(c, picked || installed, installed ? sky : accent, std::to_string(number));
        Bounds text{b.west + (rtl ? 48 : 50), b.south + 2, b.east - (rtl ? 50 : 48), b.north - 2};
        if (update || (!offered && !installed)) {
            const Point at{rtl ? text.west + 12 : text.east - 12, y};
            icon(at, update ? "refresh-google" : "warning-google", 22, amber);
            (rtl ? text.west : text.east) += rtl ? 28 : -28;
        }
        label(text, chartName(p), 16, picked ? accent : offered || installed ? ink : muted(), false, true);
        press(b, [this, id = p.id, direct = !installed && (offered || picked)] {
            if (direct)
                toggle(id);
            else
                details(id);
        });
    }
    void products(const Cart &cart) {
        std::vector<const api::PackInfo *> items;
        const bool filtered = viewer && viewer->filter != ViewerPacks::Filter::all;
        for (auto &r : regions())
            for (auto p : r.charts) {
                const auto words = [&] {
                    return widgets::foldCase(tr(packRegion(*p)) + " " + packRegion(*p) + " " + r.key + " " + chartName(*p) + " " +
                                             packName(*p) + " " + p->name + " " + p->region + " " + p->id + " " + p->provider);
                };
                if (!region.empty() ? r.key == region : !search.empty() ? words().find(search) != std::string::npos
                                                                        : filtered && viewer->matches(*p))
                    items.push_back(p);
            }
        head(!region.empty() ? tr(ui::packLabel(region, region)) : !search.empty() ? search : tr("Charts near this location"),
             [this] { back(); });
        notices();
        reserve();
        const double height = bottom - top;
        auto [area, body] = panes(.5, std::clamp(height * .42, 90., 260.));
        paint.box({area.west - 1, area.south - 1, area.east + 1, area.north + 1}, {edge(), 0, 2}, 5, 2);
        WorldMap world(area, regionExtent(region, items));
        world.land(*this);
        std::vector<Point> places;
        for (auto p : items) {
            const bool on = chosen(*p, cart);
            world.coverage(*this, *p, on ? accent : coral, on ? 110 : 0, on ? 2 : 1.4);
            places.push_back(world.marker(*p, 18));
        }
        // Numbers must not cover each other.
        for (int pass = 0; pass < 24; ++pass)
            for (size_t a = 0; a < places.size(); ++a)
                for (size_t b = 0; b < a; ++b) {
                    double dx = places[a].x - places[b].x, dy = places[a].y - places[b].y;
                    double gap = std::hypot(dx, dy);
                    if (gap >= 32)
                        continue;
                    if (gap < .01)
                        dx = 1, dy = 0, gap = 1;
                    const double shift = (32 - gap) / 2 / gap;
                    for (auto [index, sign] : {std::pair(a, 1.), std::pair(b, -1.)}) {
                        auto &p = places[index];
                        p.x = std::clamp(p.x + sign * dx * shift, area.west + 18, area.east - 18);
                        p.y = std::clamp(p.y + sign * dy * shift, area.south + 18, area.north - 18);
                    }
                }
        for (size_t i = 0; i < items.size(); ++i) {
            const bool installed = packCurrent(*items[i]);
            mark(places[i], chosen(*items[i], cart), installed ? sky : accent, std::to_string(i + 1));
        }
        if (items.empty()) {
            label(body, tr("No charts here"), 18, muted());
            chartsFooter(cart);
            return;
        }
        controls.push_back({area, {}, [this, world, places, items](Point p) {
            // The nearest number wins. Elsewhere the smallest chart that covers the place does.
            const api::PackInfo *found{};
            double best = 26;
            for (size_t i = 0; i < items.size(); ++i)
                if (const double d = std::hypot(places[i].x - p.x, places[i].y - p.y); d < best) {
                    best = d;
                    found = items[i];
                }
            if (!found) {
                double size = 1e9;
                for (auto item : items)
                    if (Footprint{*item}.covers(world.position(p))) {
                        double extent = 0;
                        for (const auto &b : item->bounds)
                            extent += (b.east < b.west ? b.east + 360 - b.west : b.east - b.west) * (b.north - b.south);
                        if (extent < size) {
                            size = extent;
                            found = item;
                        }
                    }
            }
            if (!found)
                return;
            if (packCurrent(*found) || (!packAvailable(*found) && !selected.contains(found->id)))
                details(found->id);
            else
                toggle(found->id);
        }});

        std::vector<std::string> offered;
        for (auto p : items)
            if (packAvailable(*p) && !packCurrent(*p))
                offered.push_back(p->id);
        if (offered.size() > 1) {
            const bool all = std::ranges::all_of(offered, [&](auto &id) { return selected.contains(id); });
            const Bounds b{body.west, body.south, body.east, body.south + 44};
            paint.box(b, {accent, blend(card, accent, all ? 24 : 10), 1}, 1, 12);
            mark({rtl ? b.east - 26 : b.west + 26, b.center().y}, all, accent, "＋");
            label({b.west + (rtl ? 8 : 50), b.south, b.east - (rtl ? 50 : 8), b.north}, tr("Add all charts"), 17, accent, true, true);
            press(b, [this, offered, all] {
                for (auto &id : offered)
                    if (all)
                        selected.erase(id);
                    else
                        selected.insert(id);
                selectionChanged();
            });
            body.south = b.north + 6;
        }
        grid(body, int(items.size()), 1, 60, 84, [&](Bounds b, int i) { product(b, *items[i], cart, i + 1); });
        chartsFooter(cart);
    }

    // One chart: where it is, what comes with it and what can be done with it.
    void details(const std::string &id) {
        open(nameOf(id), [this, id, name = nameOf(id)] {
            Cart cart(catalogue, selected, autoRelief);
            auto p = cart.find(id);
            if (!p)
                if (auto it = std::ranges::find(inventory.packs, id, &api::PackInfo::id); it != inventory.packs.end())
                    p = &*it;
            if (!p)
                return;
            const bool installed = !p->installedRevision.empty() || p->installedOnly;
            const bool picked = cart.ids.contains(id), fixed = id == "world-shapes" || cart.automatic.contains(id);
            const bool offered = remote && !fixed && !packCurrent(*p) && (packAvailable(*p) || picked);
            // Without the published catalogue, look there first for what can't be used any more.
            const bool update = !offered && !config.network.offline &&
                                (published ? packUpdate(*p) : installed && (p->outdated || p->installedExpired));
            if (offered || update)
                reserve();
            auto [area, body] = panes(.46, std::clamp((bottom - top) * .4, 80., 260.));
            paint.box({area.west - 1, area.south - 1, area.east + 1, area.north + 1}, {edge(), 0, 2}, 5, 2);
            const bool place = !p->coverage.empty() || !p->bounds.empty();
            WorldMap world(area, regionExtent(place ? "" : "World", {p}));
            world.land(*this);
            world.coverage(*this, *p, accent, 90, 2);

            const auto publisher = !p->name.empty() && p->name != name ? p->name : tr(packProduct(*p));
            // The title may be cut short on a phone. This page has to give the whole name.
            const bool cut = fitText(name, right - left - 64, 48, 22, 18, true).lines.back().ends_with("…");
            const double about = cut ? 62 : 36;
            label({body.west, body.south, body.east, body.south + about}, cut ? name + " · " + publisher : publisher, 15,
                  cut ? ink : muted(), false, true);
            body.south += about + 6;
            if (const auto child = cart.relief(*p); child && remote && !autoRelief && !packCurrent(*child)) {
                switchTile({body.west, body.south, body.east, body.south + 48}, {}, violet, tr("3D relief"),
                           selected.contains(child->id), [this, id = child->id] { toggle(id); });
                body.south += 56;
            }
            if (!packCurrent(*p) && transferBytes(*p))
                row(tr("Download"), {}, false, sizeText(transferBytes(*p)), "file-download-google", accent);
            if (p->installedBytes)
                row(tr("On disk"), {}, false, sizeText(p->installedBytes), "database", coral);
            if (installed) {
                row(tr("Verify installation"), [this, id] {
                    closeSheets();
                    if (id == "world-shapes") {
                        verify();
                        return;
                    }
                    Request r;
                    r.action = Action::verify;
                    r.ids = {id};
                    jobs.start(config, r, [this](auto &) { message = "Verified"; });
                }, false, {}, "check-google", sky);
                row(tr("Remove"), [this, id] { removePacks(id); }, false, {}, "delete", coral);
            }
            if (p->generatedUtc.size() >= 10) {
                auto date = p->generatedUtc.substr(0, 10);
                // An update shows what it replaces.
                const auto before = std::ranges::find(inventory.packs, id, &api::PackInfo::id);
                if (published && packUpdate(*p) && before != inventory.packs.end() && before->generatedUtc.size() >= 10)
                    date = before->generatedUtc.substr(0, 10) + " → " + date;
                row(tr("Published"), {}, false, date, "time", muted());
            }
            list(body);
            if (update)
                footer(tr("Update"), "refresh-google", [this, id] { this->update({id}); });
            if (offered)
                footer(tr(picked ? "Remove" : "Add"), picked ? "delete" : "check-google", [this, id] {
                    closeSheet();
                    toggle(id);
                });
        });
    }

    // Everything that is about to be downloaded, with the room it takes.
    void selection() {
        open(tr("Selected charts"), [this] {
            Cart cart(catalogue, selected, autoRelief);
            reserve();
            const auto need = plan ? plan->installationBytes : cart.installationBytes;
            const auto room = plan ? plan->availableBytes : catalogue.availableBytes;
            const bool fits = !plan || fitsStorage(*plan);
            const Bounds gauge{left, top, right, top + 54};
            panel(gauge, false);
            badge(mirror({left + 10, top + 9, left + 46, top + 45}).center(), 36, "database", fits ? sky : coral);
            const Bounds text = mirror({left + 56, top + 4, right - (viewer || flags.directory ? 10 : 34), top + 34});
            label(text, sizeText(need) + " / " + sizeText(room), 17, ink, true, true);
            bar(text.west, top + 39, wide(text), room ? double(need) / double(room) : 0, fits ? accent : coral, 7);
            if (!viewer && !flags.directory) {
                chevron(mirror({right - 30, top, right - 4, gauge.north}).center(), true, muted());
                press(gauge, [this] { browse({}, false); });
            }
            const Bounds body{left, gauge.north + 8, right, bottom};
            std::vector<std::string> ids{"world-shapes"};
            for (auto &id : cart.ids)
                if (id != "world-shapes")
                    ids.push_back(id);
            grid(body, int(ids.size()), split() ? 2 : 1, 50, 64, [&](Bounds b, int i) {
                const auto &id = ids[i];
                const auto p = cart.find(id);
                const auto symbol = packIcon(id, p ? p->type : "");
                const bool missing = cart.unavailable.contains(id), done = p && packCurrent(*p);
                const bool fixed = id == "world-shapes" || cart.automatic.contains(id);
                panel(b);
                const double y = b.center().y, side = 36;
                badge({rtl ? b.east - 8 - side / 2 : b.west + 8 + side / 2, y}, side, missing ? "warning-google" : symbol,
                      missing ? coral : packHue(symbol));
                auto flip = [&](Bounds a) {
                    return rtl ? Bounds{b.west + b.east - a.east, a.south, b.west + b.east - a.west, a.north} : a;
                };
                const double amount = missing ? 100 : 74, end = b.east - (fixed ? 8 : 46);
                label(flip({b.west + 50, b.south + 2, end - amount, b.north - 2}), nameOf(id), 16, ink,
                      false, true);
                label(flip({end - amount, b.south, end, b.north}),
                      missing ? tr("Unavailable") : done ? "✓" : p && transferBytes(*p) ? sizeText(transferBytes(*p)) : "", 16,
                      missing ? coral : muted(), true);
                if (!fixed) {
                    const Bounds bin{rtl ? b.west : b.east - 48, b.south, rtl ? b.west + 48 : b.east, b.north};
                    icon(bin.center(), "delete", 24, coral);
                    press(bin, [this, id] { toggle(id); });
                }
                if (p)
                    press(b, [this, id] { details(id); });
            });
            if (cart.pending)
                footer(downloadLabel(cart), "file-download-google", fits ? Click([this] { download(); }) : Click{});
            else
                footer("OK", "check-google", [this] { closeSheet(); });
        });
    }

    // Files from a drive. Show what they hold before anything is copied.
    void importPage() {
        const bool fits = fitsStorage(*plan), base = includesBase();
        head(tr("Import from files"), [this] { back(); }, viewer != nullptr);
        if (!fits || !base)
            banner(tr(!fits ? "Not enough space. Remove packs or change drive." : "Choose files with the world basemap."));
        else
            notices();
        for (auto &p : plan->packs) {
            const auto symbol = packIcon(p.id, p.type);
            row(chartName(p), {}, false, p.installedBytes ? sizeText(p.installedBytes) : "✓", symbol, packHue(symbol));
        }
        reserve();
        list({left, top, right, bottom}, split() ? 2 : 1);
        footer(tr("Install"), "file-download-google", fits && base ? Click([this] { approve(); }) : Click{});
    }
    void charts() {
        if (plan && !media.empty())
            importPage();
        else if (!remote)
            library();
        else {
            Cart cart(catalogue, selected, autoRelief);
            if (!region.empty() || !search.empty() || (viewer && viewer->filter != ViewerPacks::Filter::all))
                products(cart);
            else
                regionPage(cart);
        }
    }

    // --- Work in progress ---

    std::string failureText() const {
        auto reason = widgets::foldCase(jobs.error);
        if (chartsChanged())
            return "Charts changed. Retry to review them again.";
        if (reason.find("space") != std::string::npos || reason.find("disk full") != std::string::npos)
            return "Storage full. Free space or choose another drive.";
        if (reason.find("cancel") != std::string::npos)
            return "Cancelled. Retry to reuse saved data.";
        if (!media.empty() && step == chartsPage)
            return "Could not open these charts. Check the folder.";
        if (reason.find("hash") != std::string::npos || reason.find("checksum") != std::string::npos ||
            reason.find("damaged") != std::string::npos)
            return "Damaged data. Retry to check the files again.";
        if (verifying && step == installPage)
            return "Basemap check failed. Go back to repair or retry.";
        if (reason.find("timeout") != std::string::npos || reason.find("network") != std::string::npos ||
            reason.find("http") != std::string::npos || reason.find("connect") != std::string::npos)
            return "Connection failed. Reconnect and retry.";
        return step == installPage ? "Installation stopped. Check storage and retry."
                                   : "Check the connection and chart folder, then retry.";
    }
    bool chartsChanged() const {
        const auto reason = widgets::foldCase(jobs.error);
        return reason.starts_with("chart files changed") || reason.find("installed revision changed") != std::string::npos;
    }
    void retry() {
        if (verifying) {
            verify();
            return;
        }
        const bool stale = chartsChanged();
        closeSheets();
        page = 0;
        step = chartsPage;
        jobs.error.clear();
        if (!media.empty())
            preview();
        else if (renewing())
            update(updating, true); // The publisher may have replaced the revision again.
        else if (stale || !remote)
            catalogueRequest();
        else
            download();
    }

    bool quiet{}, moving{};
    std::optional<double> phase() const {
        if (!moving)
            return {};
        return (SDL_GetTicks() % 3200) * (360. / 3200);
    }
    // A short wait without a list to show.
    void waiting(const std::string &text, std::optional<double> ratio = {}) {
        moving = true;
        double radius = std::clamp(std::min(bottom - top - 70, right - left) * .3, 24., 90.);
        Point c{(left + right) / 2, (top + bottom - 50) / 2};
        ring(c, radius, ratio, sky, phase());
        label({left, c.y + radius + 14, right, c.y + radius + 58}, text, 20, sky, true);
    }
    void abandon() {
        stopThen([this] {
            // The first run has no other page of charts to return to.
            if (!remote && !viewer && !single && !repair && (!profile.complete() || inventory.packs.empty()))
                go(boatPage);
        });
    }
    void busyPage() {
        head(tr("Charts"), stopping() ? Click{} : Click([this] { abandon(); }), viewer != nullptr);
        waiting(tr(stopping() ? "Stopping…" : "Loading charts"));
    }
    void installationDetails() {
        open(tr("Installation details"), [this] {
            BatchProgress batch(jobs.snapshot());
            if (batch.total)
                row(tr("Downloaded"), {}, false, sizeText(batch.received) + " / " + sizeText(batch.total), "file-download-google", accent);
            if (batch.rate >= 1)
                row(tr("Speed"), {}, false, sizeText(uint64_t(batch.rate)) + "/s", "speed", sky);
            for (auto &event : batch.rows) {
                auto value = tr(batch.description(event));
                if (event.stage == Stage::downloading && event.bytesToDownload)
                    value = sizeText(event.bytesDownloaded) + " / " + sizeText(event.bytesToDownload);
                else if (event.stage != Stage::installed && event.bytesToExtract)
                    value = sizeText(event.bytesExtracted) + " / " + sizeText(event.bytesToExtract);
                const auto symbol = packIcon(event.packId, {});
                row(nameOf(event.packId), {}, false, value, symbol, packHue(symbol));
            }
            if (!jobs.error.empty())
                row(tr("Failed"), [this] { failureDetails(); }, false, {}, "warning-google", coral);
            list({left, top, right, bottom}, wide(foot) >= 760 ? 2 : 1);
        });
    }
    void progress() {
        BatchProgress batch(jobs.snapshot());
        const bool running = jobs.task.has_value();
        head(tr("Charts"), stopping() ? Click{} : Click([this] {
            if (jobs.task)
                confirmStop([this] { go(chartsPage); });
            else
                go(chartsPage);
        }));
        notices();
        reserve();
        if (stopping()) {
            waiting(tr("Stopping…"));
            if (viewer)
                footer(tr("Hide"), "chart", [this] { viewer->minimize = true; });
            return;
        }
        quiet = jobs.quiet();
        const auto count = batch.rows.size();
        if (running && (verifying || !count)) {
            const auto work = batch.current();
            waiting(tr(verifying ? "Checking world basemap" : "Preparing charts"), work ? work->overallFraction : std::nullopt);
        } else if (count)
            installation(batch, running);
        if (running) {
            auto cancel = [this] { jobs.task->request_stop(); };
            if (viewer) {
                const auto rest = footer(tr("Hide"), "chart", [this] { viewer->minimize = true; }, split() ? 0 : (right - left) * .44);
                button(split() ? mirror({left, rest.south, left + 200, rest.north}) : rest, tr("Cancel"), cancel);
            } else {
                button(split() ? Bounds{(left + right) / 2 - 130, foot.south, (left + right) / 2 + 130, foot.north} : foot,
                       tr("Cancel"), cancel);
            }
            return;
        }
        const bool base = !verifying && (hasBase() || std::ranges::any_of(batch.rows, [](auto &e) {
            return e.packId == "world-shapes" && e.stage == Stage::installed;
        }));
        const auto rest = footer(tr("Retry"), "refresh-google", [this] { retry(); }, base && !split() ? (right - left) * .44 : 0);
        // The basemap is enough to go sailing with. The rest can follow later.
        if (base)
            button(split() ? mirror({left, rest.south, left + 200, rest.north}) : rest, tr("Next"), [this] { verify(); });
    }
    void installation(const BatchProgress &batch, bool running) {
        const auto count = batch.rows.size();
        const auto work = batch.current();
        const bool installing = work && BatchProgress::installing(work->stage);
        const bool downloading = batch.active && !installing;
        const auto eta = batch.downloadTime();
        const unsigned tint = !running ? coral : installing ? amber : sky;
        moving = running && (installing || quiet || !downloading);
        auto [side, body] = panes(.34, std::clamp((bottom - top) * .3, 84., 130.));
        paint.box(side, {blend(card, tint, 44), blend(card, tint, 8), 1}, 1, 14);
        press(side, [this] { installationDetails(); });
        const double height = tall(side);
        const double radius = split() ? std::min(wide(side) * .3, (height - 96) / 2.3) : height * .36;
        Point c = side.center();
        if (split())
            c.y = side.south + 14 + radius * 1.1;
        else
            c.x = rtl ? side.east - radius - 18 : side.west + radius + 18;
        ring(c, radius, batch.fraction(), tint, phase());
        Bounds text = side;
        if (split())
            text.south = c.y + radius + 10;
        else
            (rtl ? text.east : text.west) = c.x + (rtl ? -radius - 14 : radius + 14);
        const auto activity = !work || !running ? tr("Stopped")
                              : downloading && quiet ? tr("Waiting for data") : tr(batch.description(*work));
        const double line = std::min(30., tall(text) / 3), start = text.center().y - line * 1.5;
        auto middle = [&](int i) { return Bounds{text.west, start + i * line, text.east, start + (i + 1) * line}; };
        label(middle(0), activity, 19, tint, true);
        label(middle(1), std::format("✓ {} / {}", batch.installed, count), 18, ink, true);
        if (downloading && eta && !quiet)
            label(middle(2), timeText(*eta), 17, muted());

        Cart cart(plan ? *plan : catalogue, selected, autoRelief);
        grid(body, int(count), 1, 52, 72, [&](Bounds b, int i) {
            const auto &e = batch.rows[i];
            const auto p = cart.find(e.packId);
            const auto state = e.stage;
            const bool fetching = state == Stage::downloading, done = state == Stage::installed;
            const bool waits = state == Stage::queued || state == Stage::waitingForInstall || state == Stage::cancelled;
            const unsigned tone = state == Stage::failed ? coral : done ? accent : BatchProgress::installing(state) ? amber
                                  : waits ? muted() : sky;
            auto ratio = e.overallFraction;
            if (fetching && e.bytesToDownload)
                ratio = double(e.bytesDownloaded) / double(e.bytesToDownload);
            panel(b);
            const auto symbol = packIcon(e.packId, p ? p->type : "");
            const double y = b.center().y, badgeSide = 36;
            badge({rtl ? b.east - 8 - badgeSide / 2 : b.west + 8 + badgeSide / 2, y}, badgeSide, symbol, packHue(symbol));
            Bounds name{b.west + (rtl ? 64 : 52), b.south + 3, b.east - (rtl ? 52 : 64), y + 6};
            const Bounds share{rtl ? b.west : b.east - 62, b.south, rtl ? b.west + 62 : b.east, b.north - 4};
            label(name, nameOf(e.packId), 16, ink, false, true);
            label({name.west, y + 4, name.east, b.north - 8}, tr(batch.description(e)), 14, tone, false, true);
            if (done)
                icon(share.center(), "check-google", 28, accent);
            else if (state == Stage::failed)
                icon(share.center(), "warning-google", 26, coral);
            else if (waits)
                icon(share.center(), "pending", 24, muted());
            else if (ratio)
                label(share, std::format("{}%", int(std::clamp(*ratio, 0., 1.) * 100)), 18, tone, true);
            if (!done && !waits && ratio)
                bar(b.west + 8, b.north - 7, wide(b) - 16, *ratio, tone, 4);
            press(b, [this] { installationDetails(); });
        });
    }

    // --- The end ---

    std::string startLabel() const {
        const auto &place = j.at("startup");
        if (place.contains("latitude") && place.contains("longitude")) {
            const double y = place.at("latitude").get<double>(), x = place.at("longitude").get<double>();
            return std::format("{:.2f}° {}  {:.2f}° {}", std::abs(y), y < 0 ? "S" : "N", std::abs(x), x < 0 ? "W" : "E");
        }
        return place.value("world", false) ? tr("World overview") : "+";
    }
    void startingView() {
        open(tr("Starting view"), [this] {
            auto &place = j["startup"];
            row(tr("World overview"), [this] {
                j["startup"] = {{"world", true}};
                closeSheet();
                checkpoint();
            }, place.value("world", false), {}, "chart-national-language-proposal-2", sky);
            for (bool vertical : {true, false}) {
                const std::string key = vertical ? "latitude" : "longitude", name = tr(vertical ? "Latitude" : "Longitude");
                std::optional<double> value;
                if (place.contains(key))
                    value = place.at(key).get<double>();
                const Sides between{vertical ? "N" : "E", vertical ? "S" : "W", value && *value < 0};
                row(name, [=, this] {
                    edit(name, value ? trimmed(std::abs(*value), 6) : "", true, [this, key, vertical](const std::string &s) {
                        if (s.empty())
                            j["startup"].erase(key);
                        else {
                            const double degrees = parse(s, 0, vertical ? 85 : 180);
                            j["startup"][key] = second && degrees != 0 ? -degrees : degrees;
                            j["startup"]["world"] = false;
                        }
                    }, between);
                }, false, value ? std::format("{:.4f}° {}", std::abs(*value), *value < 0 ? between.second : between.first) : "+",
                   vertical ? "arrow-bidirectional-vertical" : "arrow-bidirectional-horizontal", amber);
            }
            for (auto &p : inventory.packs)
                if (chartPack(p) && !p.bounds.empty())
                    row(chartName(p), [this, b = p.bounds.front()] {
                        const double east = b.east < b.west ? b.east + 360 : b.east;
                        j["startup"] = {{"latitude", (b.south + b.north) / 2},
                                        {"longitude", std::remainder((b.west + east) / 2, 360.)}};
                        closeSheet();
                        checkpoint();
                    }, false, {}, "chart", accent);
            list({left, top, right, bottom}, split() ? 2 : 1);
        });
    }
    void readyView() {
        head(tr("All set"), [this] { back(); }, viewer != nullptr);
        notices();
        reserve();
        const auto count = std::ranges::count_if(inventory.packs, chartPack);
        if (viewer) {
            for (const auto &p : inventory.packs)
                if (p.id != "world-shapes") {
                    const auto symbol = packIcon(p.id, p.type);
                    row(chartName(p), [this, id = p.id] { details(id); }, false, "✓", symbol, packHue(symbol));
                }
            list({left, top, right, bottom}, split() ? 2 : 1);
            footer(tr("Close"), "check-google", [this] { quit = true; });
            return;
        }
        const double height = bottom - top, tiles = split() ? std::clamp(height * .5, 84., 170.) : std::min(height, 2 * 130.);
        if (const double spare = height - tiles - 8; spare >= 90) {
            const double r = std::min(54., spare / 2 - 14);
            const Point c{(left + right) / 2, top + spare / 2};
            paint.box({c.x - r - 9, c.y - r - 9, c.x + r + 9, c.y + r + 9}, {0, blend(bg, accent, 20), 0}, 1, r + 9);
            paint.box({c.x - r, c.y - r, c.x + r, c.y + r}, {0, accent, 0}, 2, r);
            stroke({{c.x - r * .45, c.y + r * .02}, {c.x - r * .12, c.y + r * .36}, {c.x + r * .48, c.y - r * .32}}, bg, r * .17);
            top += spare + 8;
        }
        const auto name = j["vessel"].value("name", "");
        const auto v = profile.vessel();
        struct Cell {
            std::string icon;
            unsigned hue;
            std::string name, value;
            Click click;
        };
        const Cell cells[] = {
            {typeIcon(), sky, tr("My boat"), !name.empty() ? name : v.lengthMeters ? meters(v.lengthMeters) : "+",
             [this] { go(boatPage); recheck = true; }},
            {"satellite-full", amber, tr("GPS antenna"), antennaSummary(), [this] { openGps(readyPage); }},
            count ? Cell{"chart", accent, tr("Charts"), std::to_string(count), [this] { visit(chartsPage); }}
                  : Cell{"warning-google", coral, tr("No detailed nautical charts installed."), "", [this] { visit(chartsPage); }},
            {"location-generic", violet, tr("Starting view"), startLabel(), [this] { startingView(); }}};
        grid({left, top, right, bottom}, 4, split() ? 4 : 2, 60, 170, [&](Bounds b, int i) {
            tile(b, cells[i].icon, cells[i].hue, cells[i].name, cells[i].value, cells[i].click);
        });
        footer(tr("Start Chartplotter"), "media-play", [this] { next(); });
    }
    void settingsView() {
        head(tr("Settings"), [this] { back(); }, true);
        notices();
        reserve();
        auto edit = [this](int target) {
            return Click([this, target] {
                if (target == gpsPage)
                    openGps(settingsPage);
                else
                    go(target);
                single = true;
            });
        };
        struct Cell {
            std::string icon;
            unsigned hue;
            std::string name, value;
            Click click;
        };
        const Cell cells[] = {
            {"chart-national-language-proposal-2", sky, tr("Language"), languageName(), [this] { chooseLanguage(); }},
            {"measure-google", amber, tr("Units"), "", edit(startPage)},
            {typeIcon(), accent, tr("My boat"), j["vessel"].value("name", ""), edit(boatPage)},
            {"satellite-full", amber, tr("GPS antenna"), antennaSummary(), edit(gpsPage)},
            {"chart", coral, tr("Charts"), "", edit(chartsPage)},
            {networkIcon(), sky, tr("Network"), tr(networkMode()), [this] { networkSheet(); }},
            {"route", accent, tr("Routes"), "", [this] { routingSettings(); }},
            {"undo-iec", violet, tr("Setup Wizard"), "", [this] {
                 single = false;
                 go(startPage);
             }}};
        grid({left, top, right, bottom}, int(std::size(cells)), split() ? 4 : 2, 84, 150, [&](Bounds b, int i) {
            tile(b, cells[i].icon, cells[i].hue, cells[i].name, cells[i].value, cells[i].click);
        });
        footer(tr("Save"), "check-google", [this] { next(); });
    }

    // An antenna beyond the hull is rare. Ask once.
    bool checkHull(std::function<void()> then) {
        if (!outside(profile.vessel()) || confirmed)
            return true;
        choose(tr("Outside hull"), {{"Confirm external antenna", "satellite-full"}}, [this, then](auto) {
            confirmed = true;
            then();
        });
        return false;
    }
    void finish() {
        auto v = profile.vessel();
        if (bool(v.antennaForwardMeters) != bool(v.antennaStarboardMeters)) {
            openGps(step);
            message = "Required";
            return;
        }
        if (!checkHull([this] { finish(); }))
            return;
        auto &place = j["startup"];
        if (place.contains("latitude") != place.contains("longitude")) {
            startingView();
            message = "Enter both coordinates";
            return;
        }
        Profile saved = profile;
        auto &setup = saved.data["setup"];
        setup["completed"] = true;
        setup["wizardVersion"] = 1;
        setup["autoRelief"] = autoRelief;
        setup.erase("step");
        setup.erase("selected");
        saved.save(file);
        profile = std::move(saved);
        quit = finished = true;
    }
    void next() {
        switch (step) {
        case startPage:
            go(single ? settingsPage : boatPage);
            break;
        case boatPage:
        case gpsPage: {
            const auto v = profile.vessel();
            if (step == gpsPage && bool(v.antennaForwardMeters) != bool(v.antennaStarboardMeters)) {
                message = "Required";
                return;
            }
            if (!checkHull([this] { next(); }))
                return;
            if (step == gpsPage || single || recheck)
                back();
            else
                go(chartsPage);
            break;
        }
        case readyPage:
            if (viewer)
                quit = true;
            else if (verified)
                finish();
            break;
        case settingsPage:
            refresh();
            if (ready(config))
                finish();
            else {
                single = false;
                repair = true;
                go(chartsPage);
            }
            break;
        default:
            break;
        }
    }

    // --- Frames and input ---

    void draw(Point size) {
        start(size);
        moving = false;
        boat = {};
        if (commit) {
            keyboard();
            return;
        }
        if (jobs.task && step == chartsPage) {
            busyPage();
            return;
        }
        if (!sheets.empty()) {
            // Drawing works on a copy. A tap may close the sheet it belongs to.
            auto sheet = sheets.back();
            header(sheet.title, [this] { closeSheet(); }, sheet.document);
            notices(false);
            sheet.draw();
            return;
        }
        switch (step) {
        case startPage: welcome(); break;
        case boatPage: boatPageView(); break;
        case gpsPage: antenna(); break;
        case chartsPage: charts(); break;
        case installPage: progress(); break;
        case readyPage: readyView(); break;
        default: settingsView(); break;
        }
    }

    bool pollJobs() {
        if (!jobs.poll(bool(stopped)))
            return false;
        // The page under the finger has changed.
        pressed.reset();
        if (auto next = std::exchange(stopped, nullptr))
            next();
        return true;
    }
    void release(Point p) {
        const auto press = *std::exchange(pressed, std::nullopt);
        if (std::exchange(drag, false)) {
            checkpoint();
            return;
        }
        const double dx = p.x - press.start.x, dy = p.y - press.start.y;
        if (pages > 1 && std::abs(dy) > 40 && std::abs(dy) > std::abs(dx)) {
            turn(dy < 0 ? 1 : -1);
            return;
        }
        // Act on what was pressed, and only while it is still there.
        if (press.area.valid() && widgets::contains(press.area, p) && press.area == target(p)) {
            message.clear();
            activate(p);
        }
    }
    Bounds target(Point p) const {
        auto it = std::ranges::find_if(controls, [&](const auto &c) { return widgets::contains(c.area, p); });
        return it == controls.end() ? Bounds{} : it->area;
    }
    void key(SDL_Keycode key) {
        if (commit) {
            if (key == SDLK_BACKSPACE)
                erase();
            if (key == SDLK_RETURN || key == SDLK_KP_ENTER || key == SDLK_ESCAPE)
                finishEdit(key != SDLK_ESCAPE);
            return;
        }
        if (key == SDLK_ESCAPE) {
            if (!jobs.task || (step == installPage && !sheets.empty()))
                back();
            else if (viewer)
                viewer->minimize = true;
            else if (step == installPage)
                jobs.task->request_stop();
            else if (!stopped)
                abandon();
            return;
        }
        if (key == SDLK_RIGHT || key == SDLK_PAGEDOWN)
            turn(1);
        if (key == SDLK_LEFT || key == SDLK_PAGEUP)
            turn(-1);
        const int n = int(controls.size());
        if (!n)
            return;
        if (key == SDLK_TAB || key == SDLK_DOWN)
            focus = (focus + 1) % n;
        if (key == SDLK_UP)
            focus = (focus + n - 1) % n;
        if (key == SDLK_RETURN || key == SDLK_KP_ENTER || key == SDLK_SPACE) {
            message.clear();
            if (focus >= 0 && focus < n)
                activate(controls[focus].area.center());
            else if (auto action = confirm)
                action();
        }
    }
    void input(SDL_Event e) {
        if (e.type == SDL_WINDOWEVENT) {
            if (e.window.event == SDL_WINDOWEVENT_FOCUS_LOST || e.window.event == SDL_WINDOWEVENT_SIZE_CHANGED) {
                pressed.reset();
                drag = false;
            }
            return;
        }
        if (e.type == SDL_QUIT) {
            checkpoint();
            quit = true;
            return;
        }
        if (e.type == SDL_TEXTINPUT) {
            if (commit)
                buffer += e.text.text;
            return;
        }
        if (e.type == SDL_KEYDOWN) {
            pressed.reset();
            key(e.key.keysym.sym);
            return;
        }
        if (e.type == SDL_MOUSEWHEEL) {
            if (e.wheel.y)
                turn(e.wheel.y > 0 ? -1 : 1);
            return;
        }
        const auto pointer = widgets::pointerEvent(e, {w, h});
        if (!pointer)
            return;
        using Track = widgets::PointerOwner::Step;
        if (pressed) {
            const auto next = pressed->owner.follow(*pointer);
            if (next == Track::other)
                return;
            pressed->at = pointer->position;
            if (next == Track::move) {
                if (drag)
                    move(pointer->position);
                return;
            }
            if (next == Track::up) {
                if (drag)
                    move(pointer->position);
                release(pointer->position);
                return;
            }
            pressed.reset();
            drag = false;
        }
        if (pointer->phase != widgets::PointerEvent::Phase::down || !pointer->primary())
            return;
        const auto p = pointer->position;
        pressed = Press{widgets::PointerOwner(*pointer), p, p, target(p)};
        focus = -1;
        if (boat.valid() && !commit && widgets::contains({boat.west - 30, boat.south - 24, boat.east + 30, boat.north + 24}, p)) {
            drag = true;
            move(p);
        }
    }
    void theme(ChartPalette palette) {
        static_cast<widgets::SetupColors &>(*this) = {};
        if (palette == ChartPalette::night) {
            // One dim red hue at night. Icons and words tell the cards apart.
            bg = color(32, 14, 21);
            card = color(60, 29, 34);
            accent = color(244, 126, 99);
            ink = color(237, 167, 146);
            sky = amber = coral = violet = color(222, 140, 116);
            sea = color(48, 21, 27);
            land = color(116, 62, 54);
        } else if (palette == ChartPalette::dusk) {
            bg = color(14, 21, 35);
            card = color(28, 41, 58);
            ink = color(239, 212, 183);
            accent = color(136, 186, 185);
            sky = color(122, 164, 200);
            amber = color(214, 166, 104);
            coral = color(208, 126, 106);
            violet = color(158, 146, 200);
            sea = color(30, 56, 80);
            land = color(150, 134, 100);
        }
    }
    Uint32 lastFrame{};
    bool tick() {
        if (pollJobs())
            return true;
        return jobs.task && SDL_GetTicks() - lastFrame >= 200 &&
               (moving || jobs.progressChanged() || (step == installPage && sheets.empty() && quiet != jobs.quiet()));
    }
    OverlayBatch frame(Point size) {
        lastFrame = SDL_GetTicks();
        draw(size);
        if (focus >= 0 && focus < int(controls.size()))
            paint.box(controls[focus].area, {ink, 0, 3}, 9, 10);
        if (pressed && !drag && pressed->area.valid() && widgets::contains(pressed->area, pressed->at))
            paint.box(pressed->area, {accent, widgets::withAlpha(ink, 46), 2}, 9, 10);
        return block.replace(std::move(paint));
    }
};
} // namespace
#ifdef CHART_API_STANDALONE_SETUP
bool wizard(Profile &profile, const fs::path &file, const api::JobRequest &job, Overrides flags, int step) {
    Sdl sdl;
    SDL_Rect usable{0, 0, 1000, 660};
    SDL_GetDisplayUsableBounds(0, &usable);
    int w = std::min(1000, usable.w), h = std::min(660, usable.h);
    std::unique_ptr<SDL_Window, decltype(&SDL_DestroyWindow)> window(
        SDL_CreateWindow("BBN Chartplotter | Setup", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, w, h,
                         SDL_WINDOW_VULKAN | SDL_WINDOW_RESIZABLE | SDL_WINDOW_ALLOW_HIGHDPI |
                             (usable.h <= 500 ? SDL_WINDOW_BORDERLESS : 0)),
        SDL_DestroyWindow);
    if (!window)
        throw std::runtime_error(SDL_GetError());
    SDL_SetWindowMinimumSize(window.get(), 360, 360);
    auto scale = [&] {
        int width, height;
        SDL_GetWindowSize(window.get(), &width, &height);
        float dpi{};
        SDL_GetDisplayDPI(std::max(0, SDL_GetWindowDisplayIndex(window.get())), &dpi, nullptr, nullptr);
        setWindowScale(window.get(),
                       std::min({job.uiScale.value_or(automaticWindowScale({double(width), double(height)}, dpi)),
                                 width / 360., height / 360.}));
    };
    scale();
    auto made = api::Engine::create();
    if (!made)
        throw std::runtime_error(made.error().message);
    auto engine = std::move(made.value());
    if (auto started = engine->start(); !started)
        throw std::runtime_error(started.error().message);
    auto attached = engine->rendering().attach(api::sdl::overlayTarget(window.get()));
    if (!attached)
        throw std::runtime_error(attached.error().message);
    Wizard ui(profile, file, job, flags, step);
    ui.theme(job.configuration.portrayal.palette == api::Palette::night ? ChartPalette::night :
             job.configuration.portrayal.palette == api::Palette::dusk ? ChartPalette::dusk : ChartPalette::day);
    const bool trace = std::getenv("CHART_API_STATUS_TRACE") != nullptr;
    int lastStep = -1;
    bool dirty = true;
    while (!ui.quit) {
        dirty |= ui.tick();
        if (dirty) {
            auto rejected = engine->rendering().presentation()->applyUiBatch(ui.frame(windowSize(window.get()))).rejected;
            if (!rejected.empty())
                throw std::runtime_error("Unable to display setup controls");
            engine->processEvents();
            auto frame = engine->rendering().renderFrame();
            if (!frame)
                throw std::runtime_error(frame.error().message);
            dirty = !frame.value();
            if (trace && !dirty && !ui.jobs.task && lastStep != ui.step) {
                // Report ready pages without exposing vessel details or file paths.
                std::clog << "Setup status | " << pageNames[ui.step] << '\n' << std::flush;
                lastStep = ui.step;
            }
        }
        SDL_Event event{};
        if (SDL_WaitEventTimeout(&event, dirty ? 16 : 200)) {
            if (event.type == SDL_MOUSEMOTION && !ui.pressed)
                continue;
            if (event.type == SDL_WINDOWEVENT && event.window.event == SDL_WINDOWEVENT_SIZE_CHANGED) {
                scale();
                if (auto updated = engine->rendering().update(); !updated)
                    throw std::runtime_error(updated.error().message);
            }
            toLogicalPixels(event, windowScale(window.get()));
            try {
                ui.input(event);
            } catch (const std::exception &e) {
                ui.message = e.what();
            }
            dirty = true;
        }
    }
    return ui.finished;
}
#endif
} // namespace chart::app::setup

namespace chart::app {
// Keep the chart alive under the same setup screens. The host owns only
// the camera, visibility and placement above the other viewer controls.
struct PackManager::Panel {
    setup::Profile profile;
    setup::ViewerPacks context;
    setup::Wizard screen;
    bool visible{}, dirty{}, started{};
    ChartPalette palette{};

    Panel(bool offline, setup::PackProcess process, std::string_view agreement)
        : screen(profile, {}, {}, {true, true, true, true}, setup::chartsPage, &context, std::move(process), agreement) {
        screen.original.configuration.network.offline = offline;
        screen.block = widgets::OverlayBlock{1ULL << 46};
    }
    void open(setup::ViewerPacks::Filter filter, setup::fs::path file = {}) {
        visible = dirty = true;
        if (screen.jobs.task)
            return;
        if (started && file.empty() && filter == setup::ViewerPacks::Filter::all && !screen.quit)
            return;
        started = true;
        screen.quit = false;
        screen.step = setup::chartsPage;
        if (screen.commit)
            screen.finishEdit(false);
        screen.closeSheets();
        screen.page = 0;
        context.filter = filter;
        screen.inspect(std::move(file));
    }
};

PackManager::PackManager(bool offline, setup::PackProcess process, std::string_view text)
    : panel_(std::make_unique<Panel>(offline, std::move(process), text)) {}
PackManager::~PackManager() = default;
bool PackManager::open() const { return panel_->visible; }
void PackManager::showViewport() { panel_->open(setup::ViewerPacks::Filter::viewport); }
void PackManager::show() { panel_->open(setup::ViewerPacks::Filter::all); }
void PackManager::hide() {
    panel_->screen.pressed.reset();
    if (panel_->screen.commit)
        panel_->screen.finishEdit(false);
    panel_->visible = false;
}
void PackManager::setAutoRelief(bool enabled) { panel_->screen.autoRelief = enabled; }
void PackManager::setAgreement(bool accepted, std::function<void()> remember) {
    panel_->context.acceptedTerms = accepted;
    panel_->context.rememberTerms = std::move(remember);
}
bool PackManager::waiting() const { return panel_->screen.jobs.task.has_value(); }
bool PackManager::tick() {
    auto &p = *panel_;
    if (p.screen.tick())
        p.dirty = true;
    return p.visible && p.dirty;
}
bool PackManager::handle(const SDL_Event &event, Point) {
    auto &p = *panel_;
    if (event.type == SDL_KEYDOWN && !event.key.repeat && event.key.keysym.sym == SDLK_k &&
        (event.key.keysym.mod & KMOD_CTRL)) {
        if (open()) hide();
        else show();
        return true;
    }
    if (event.type == SDL_DROPFILE && event.drop.file) {
        std::unique_ptr<char, decltype(&SDL_free)> file(event.drop.file, SDL_free);
        if (!p.screen.jobs.task && p.screen.sheets.empty())
            p.open(setup::ViewerPacks::Filter::all, setup::path(file.get()));
        return true;
    }
    if (!open())
        return false;
    if (event.type == SDL_WINDOWEVENT) {
        p.screen.input(event);
        return false;
    }
    if (!widgets::isPointerEvent(event) && event.type != SDL_KEYDOWN && event.type != SDL_KEYUP &&
        event.type != SDL_TEXTINPUT)
        return false;
    try {
        p.screen.input(event);
    } catch (const std::exception &e) {
        p.screen.message = e.what();
    }
    if (p.screen.quit || std::exchange(p.context.minimize, false))
        hide();
    p.dirty = true;
    return true;
}
void PackManager::draw(chart_api::chart::ScreenCanvas &renderer, Point size, ChartPalette palette, const View &view,
                       std::optional<GeoPoint> boat) {
    auto &p = *panel_;
    auto &screen = p.screen;
    if (!open()) {
        if (!screen.block.empty())
            renderer.applyUiBatch(screen.block.clear());
        return;
    }
    auto &area = p.context;
    if (!p.dirty && area.size == size && palette == p.palette &&
        (area.filter == setup::ViewerPacks::Filter::all || (area.camera == view && area.position == boat)))
        return;
    area.camera = view;
    area.position = boat;
    area.size = size;
    p.palette = palette;
    p.dirty = false;
    screen.theme(palette);
    auto batch = screen.frame(size);
    for (auto &item : batch.upsert)
        item.policy.zOrder += 250;
    if (!renderer.applyUiBatch(std::move(batch)).rejected.empty()) {
        renderer.applyUiBatch(screen.block.clear());
        hide();
    }
}
} // namespace chart::app
