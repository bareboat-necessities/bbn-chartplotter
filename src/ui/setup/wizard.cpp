#include "wizard.hpp"
#include "../../app/setup/installation.hpp"
#include "../../ui_widgets/setup_controls.hpp"
#include "../viewer_interaction.hpp"
#include <bbn/chart/adapters/sdl.hpp>
#include <bbn/chart/language.hpp>
#include <format>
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
    return bool(engine.value()->storage().processPacks(verifyBase(), {}, log));
}
namespace {
using namespace std::string_literals;
using widgets::Click;
constexpr short land[] = {
#include "../world_overview.inc"
};
constexpr const char *titles[] = {
    "Welcome to BBN Chartplotter", "My boat",           "GPS antenna", "Charts and storage",
    "Installing chart data",       "Review and finish", "Settings"};
constexpr const char *stages[] = {"Queued",           "Resolving dependencies",
                                  "Checking storage", "Downloading",
                                  "Verifying",        "Extracting",
                                  "Validating",       "Registering",
                                  "Installed",        "Paused",
                                  "Cancelled",        "Failed"};
std::string tr(std::string_view key) {
    static const std::map<std::string_view, std::pair<std::string_view, std::string_view>> words{
        {"Welcome to BBN Chartplotter", {"Bienvenido a BBN Chartplotter", "Willkommen bei BBN Chartplotter"}},
        {"My boat", {"Mi barco", "Mein Boot"}},
        {"GPS antenna", {"Antena GPS", "GPS-Antenne"}},
        {"Charts and storage", {"Cartas y almacenamiento", "Karten und Speicher"}},
        {"Installing chart data", {"Instalando cartas", "Kartendaten installieren"}},
        {"Review and finish", {"Revisar y finalizar", "Prüfen und abschließen"}},
        {"Start Chartplotter", {"Iniciar Chartplotter", "Chartplotter starten"}},
        {"Next", {"Siguiente", "Weiter"}},
        {"Back", {"Atrás", "Zurück"}},
        {"Language", {"Idioma", "Sprache"}},
        {"Configure later", {"Configurar más tarde", "Später einrichten"}},
        {"Position unknown", {"Posición desconocida", "Position unbekannt"}},
        {"Reset to center", {"Centrar", "Zentrieren"}},
        {"Boat name", {"Nombre del barco", "Bootsname"}},
        {"Length", {"Eslora", "Länge"}},
        {"Beam", {"Manga", "Breite"}},
        {"Draft", {"Calado", "Tiefgang"}},
        {"Air draft", {"Calado aéreo", "Durchfahrtshöhe"}},
        {"Aft", {"Popa", "Achtern"}},
        {"Forward", {"Proa", "Vorne"}},
        {"Starboard", {"Estribor", "Steuerbord"}},
        {"Port", {"Babor", "Backbord"}},
        {"Browse catalogue", {"Ver catálogo", "Katalog öffnen"}},
        {"Install", {"Instalar", "Installieren"}},
        {"World basemap", {"Mapa mundial", "Weltkarte"}},
        {"Settings", {"Ajustes", "Einstellungen"}},
        {"Type", {"Tipo", "Typ"}},
        {"Network", {"Red", "Netzwerk"}},
        {"Storage", {"Almacenamiento", "Speicher"}},
        {"USB    ·    Import pack or directory",
         {"USB   ·   Importar paquete o carpeta", "USB   ·   Paket oder Ordner importieren"}},
        {"Relative to hull", {"Desde el casco", "Vom Rumpf"}},
        {"Relative to midship", {"Desde el centro", "Von der Schiffsmitte"}},
        {"Under-keel clearance", {"Margen bajo la quilla", "Abstand unter Kiel"}},
        {"Overhead clearance", {"Margen superior", "Abstand nach oben"}},
        {"Cruising speed", {"Velocidad de crucero", "Reisegeschwindigkeit"}},
        {"Bow", {"Proa", "Bug"}},
        {"Stern", {"Popa", "Heck"}},
        {"World overview", {"Vista mundial", "Weltübersicht"}},
        {"Save", {"Guardar", "Speichern"}},
        {"Check selection", {"Revisar selección", "Auswahl prüfen"}},
        {"Working…", {"En curso…", "In Arbeit…"}},
        {"No detailed nautical charts installed.",
         {"No hay cartas náuticas detalladas instaladas.", "Keine detaillierten Seekarten installiert."}},
        {"Configure your boat and install charts for offline use.",
         {"Configura tu barco e instala cartas para usarlas sin conexión.",
          "Boot einrichten und Karten für die Offline-Nutzung installieren."}},
        {"Retry", {"Reintentar", "Erneut versuchen"}},
        {"Cancel", {"Cancelar", "Abbrechen"}}};
    auto it = words.find(key);
    if (it != words.end()) {
        if (ui::language() == "es")
            return std::string(it->second.first);
        if (ui::language() == "de")
            return std::string(it->second.second);
    }
    static const std::map<std::string_view, std::array<const char *, 7>> headings{
#include "headings.inc"
    };
    if (auto language = headings.find(ui::language()); language != headings.end()) {
        for (int i = 0; i < 6; ++i)
            if (key == titles[i])
                return language->second[i];
        if (key == "Start Chartplotter")
            return language->second[6];
    }
    return ui::tr(key);
}
std::string sizeText(uint64_t n) {
    if (n < 1000000)
        return std::format("{} B", n);
    return n < 1000000000 ? std::format("{:.1f} MB", n / 1e6) : std::format("{:.2f} GB", n / 1e9);
}
std::string lower(std::string s) {
    for (char &c : s)
        c = char(std::tolower((unsigned char)c));
    return s;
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
struct Wizard : widgets::SetupControls {
    Profile &profile;
    Json &j;
    fs::path file;
    api::JobRequest original;
    Overrides flags;
    api::EngineOptions config;
    Installation jobs;
    int step;
    bool quit{}, finished{}, single{}, accepted{}, hull{}, forward = true, starboard = true, drag{}, shift{}, numeric{},
                                                           repair{}, confirmed{};
    std::string title, buffer, message, search, highlight;
    std::function<void(std::string)> commit;
    std::function<void()> sheet;
    Bounds boat{};
    std::set<std::string> selected, expanded;
    fs::path media;
    Report inventory, catalogue;
    std::optional<Report> plan;
    bool remote{}, verified{}, verifying{}, disconnected{};
    Wizard(Profile &p, fs::path f, const api::JobRequest &job, Overrides o, int start)
        : profile(p), j(p.data), file(std::move(f)), original(job), flags(o), step(start),
          repair(start == 3 && p.complete()) {
        auto v = p.vessel();
        forward = v.antennaForwardMeters.value_or(0) >= 0;
        starboard = v.antennaStarboardMeters.value_or(0) >= 0;
        selected = j["setup"].value("selected", std::set<std::string>{});
        selected.insert("world-shapes");
        refresh();
        if (step == 3)
            inspect();
    }
    void refresh() {
        auto job = original;
        profile.apply(job, flags);
        config = job.configuration;
        rtl = ui::language() == "ar" || ui::language() == "fa";
    }
    void checkpoint() {
        if (profile.complete())
            return;
        j["setup"]["step"] = std::min(step, 3);
        j["setup"]["selected"] = selected;
        profile.save(file);
    }
    void closeSheet() {
        page = 0;
        sheet = {};
        message.clear();
    }
    void go(int n) {
        closeSheet();
        step = n;
        focus = -1;
        jobs.error.clear();
        if (n == 3)
            inspect();
        checkpoint();
    }
    void inspect() {
        plan.reset();
        catalogue = {};
        inventory = {};
        remote = false;
        verified = false;
        media.clear();
        refresh();
        std::error_code ec;
        disconnected = repair && !fs::is_directory(directory(config), ec);
        if (disconnected) {
            message = "Reconnect storage or choose a directory";
            return;
        }
        jobs.start(config, {}, [this](auto &report) { inventory = catalogue = report; });
    }
    void edit(std::string name, std::string value, bool num, std::function<void(std::string)> cb) {
        title = name;
        buffer = value;
        numeric = num;
        commit = std::move(cb);
        message.clear();
        SDL_StartTextInput();
    }
    void finishEdit(bool apply) {
        if (apply) {
            commit(buffer);
            checkpoint();
        }
        commit = {};
        SDL_StopTextInput();
        message.clear();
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
        label({left, 0, right, 50}, title + "    " + buffer, 21);
        label({left, 48, right, 84}, message, 16, accent);
        std::string keys = numeric ? "123456789.0-"
                           : shift ? "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789 -_./:"
                                   : "abcdefghijklmnopqrstuvwxyz0123456789 -_./:";
        int cols = numeric ? 3 : std::min(11, int((right - left) / 50));
        double width = (right - left) / cols;
        for (int i = 0; i < int(keys.size()); ++i) {
            auto x = left + i % cols * width, y = 86 + i / cols * 53.;
            button({x, y, x + width - 4, y + 49}, std::string(1, keys[i]), [this, k = keys[i]] { buffer += k; });
        }
        int n = numeric ? 4 : 5;
        for (int i = 0; i < n; ++i) {
            double dx = (right - left) / n, x = left + i * dx;
            button(
                {x, h - 64, x + dx - 4, h - 8}, std::array{tr("Cancel"), "⌫"s, "Clear"s, "OK"s, "Aa"s}[i],
                [this, i] {
                    if (i == 0 || i == 3)
                        finishEdit(i == 3);
                    if (i == 1)
                        erase();
                    if (i == 2)
                        buffer.clear();
                    if (i == 4)
                        shift = !shift;
                },
                i == 3);
        }
    }
    void choose(std::string name, std::vector<std::string> choices, std::function<void(std::string)> cb) {
        title = name;
        page = 0;
        sheet = [this, choices, cb] {
            for (auto &item : choices)
                row(tr(item), [this, cb, item] {
                    closeSheet();
                    cb(item);
                });
        };
    }
    double factor() const { return j.at("units").at("dimensions") == "ft" ? .3048 : 1; }
    std::string unit() const { return j.at("units").at("dimensions").get<std::string>(); }
    std::string meters(std::optional<double> v) const {
        return v ? std::format("{:.2f} {}", *v / factor(), unit()) : "—";
    }
    void welcome() {
        static const std::vector<std::string> names = {
            "System",   "English", "Español", "Français", "Русский", "Deutsch", "Português",  "Italiano", "Nederlands",
            "Norsk",    "Svenska", "Suomi",   "日本語",   "한국어",  "Polski",  "Українська", "Türkçe",   "العربية",
            "Ελληνικά", "中文",    "فارسی",   "Српски",   "Čeština", "Română",  "Magyar"};
        static const std::vector<std::string> codes = {"auto", "en", "es", "fr", "ru", "de", "pt", "it", "nl",
                                                       "nb",   "sv", "fi", "ja", "ko", "pl", "uk", "tr", "ar",
                                                       "el",   "zh", "fa", "sr", "cs", "ro", "hu"};
        auto i = std::ranges::find(codes, ui::language()) - codes.begin();
        row(tr("Language") + "   ·   " + names.at(i), [this] {
            choose(tr("Language"), names, [this](auto value) {
                j["appearance"]["language"] = codes[std::ranges::find(names, value) - names.begin()];
                refresh();
            });
        });
        auto &units = j["units"];
        row("Maritime   ·   " + units.value("depth", "") + "   /   " + unit() + "   /   " +
                units.value("distance", "") + "   /   " + units.value("speed", ""),
            [this] {
                choose("Units", {"Maritime metric", "Maritime imperial", "Maritime fathoms", "Custom"},
                       [this](auto value) {
                           if (value == "Custom") {
                               j["units"]["custom"] = true;
                               return;
                           }
                           j["units"] = Profile().data["units"];
                           if (value != "Maritime metric") {
                               j["units"]["dimensions"] = "ft";
                               j["units"]["depth"] = value == "Maritime imperial" ? "ft" : "fathoms";
                           }
                       });
            });
        if (units.value("custom", false)) {
            for (auto &[k, items] : std::map<std::string, std::vector<std::string>>{{"dimensions", {"m", "ft"}},
                                                                                    {"depth", {"m", "ft", "fathoms"}},
                                                                                    {"distance", {"nm", "km", "mi"}},
                                                                                    {"speed", {"kn", "km/h", "mph"}},
                                                                                    {"temperature", {"C", "F"}}})
                row(k + "   ·   " + units.value(k, ""),
                    [this, k, items] { choose(k, items, [this, k](auto v) { j["units"][k] = v; }); });
        }
        row(tr("Network") + "   ·   " + j["network"].value("mode", ""), [this] {
            choose("Network", {"offline", "packs-only", "online"}, [this](auto mode) {
                j["network"]["mode"] = mode;
                refresh();
            });
        });
        row(tr("Configure your boat and install charts for offline use."));
        if (!single)
            row(tr("Configure later") + "   →   " + tr(titles[3]), [this] { go(3); });
    }
    void boatFields() {
        row(tr("Boat name") + "    " + j["vessel"].value("name", ""), [this] {
            edit(tr("Boat name"), j["vessel"].value("name", ""), false, [this](auto s) { j["vessel"]["name"] = s; });
        });
        row(tr("Type") + "    " + j["vessel"].value("type", "—"), [this] {
            choose("Boat type",
                   {"Sailing yacht", "Motor yacht", "Catamaran", "Motorboat", "Commercial vessel", "Fishing vessel",
                    "Inland vessel", "Other"},
                   [this](auto v) { j["vessel"]["type"] = v; });
        });
        static const char *keys[] = {"lengthMeters",
                                     "beamMeters",
                                     "draftMeters",
                                     "airDraftMeters",
                                     "underKeelClearanceMeters",
                                     "overheadClearanceMeters",
                                     "cruisingSpeedKnots"};
        static const char *labels[] = {
            "Length", "Beam", "Draft", "Air draft", "Under-keel clearance", "Overhead clearance", "Cruising speed"};
        for (int i = 0; i < 7; i++) {
            auto &section = j[i < 4 ? "vessel" : "routing"];
            auto k = keys[i];
            auto speed = j["units"].value("speed", "kn");
            double conversion = i != 6 ? factor() : speed == "km/h" ? 1 / 1.852 : speed == "mph" ? 1 / 1.150779448 : 1;
            auto value = section.contains(k) ? std::format("{:.3f}", section[k].get<double>() / conversion) : "";
            auto name = tr(labels[i]) + "  (" + (i == 6 ? speed : unit()) + ")";
            row(
                name + "     " + (value.empty() ? "—" : value),
                [this, k, i, name, value, conversion] {
                    highlight = k;
                    edit(name, value, true, [this, k, i, value, conversion](auto input) {
                        if (input == value)
                            return;
                        auto &target = j[i < 4 ? "vessel" : "routing"];
                        if (input.empty())
                            target.erase(k);
                        else
                            target[k] = parse(input, (i == 0 || i == 1 || i == 6) ? .0001 : 0) * conversion;
                        confirmed = false;
                    });
                },
                highlight == k);
        }
        if (!single)
            row(tr("Configure later"), [this] { go(3); });
    }
    void line(std::vector<Point> pts, unsigned c, double width = 2) {
        paint.add(OverlayScreenPath{std::move(pts), false}, {c, 0, width}, 3);
    }
    void arrow(Point start, Point end, unsigned tint, double thickness) {
        line({start, end}, tint, thickness);
        double length = std::hypot(end.x - start.x, end.y - start.y);
        if (length < 15)
            return;
        Point delta{(end.x - start.x) * 5 / length, (end.y - start.y) * 5 / length};
        for (Point tip : {start, end}) {
            line({{tip.x + delta.x - delta.y, tip.y + delta.y + delta.x},
                  tip,
                  {tip.x + delta.x + delta.y, tip.y + delta.y - delta.x}},
                 tint, thickness);
            delta = {-delta.x, -delta.y};
        }
    }
    void diagram(double x, double width) {
        double cx = x + width / 2, cy = (top + bottom) / 2;
        if (step == 1) {
            double a = width * .39;
            paint.add(
                OverlayScreenPath{{{cx - a, cy}, {cx + a, cy}, {cx + a * .63, cy + 32}, {cx - a * .8, cy + 32}}, true},
                {accent, card, 3}, 2);
            line({{cx, cy}, {cx, cy - 93}, {cx + a * .68, cy - 8}, {cx, cy - 8}}, ink);
            line({{cx - a - 8, cy + 15}, {cx + a + 8, cy + 15}}, accent);
            line({{cx, cy + 32}, {cx - 8, cy + 63}, {cx + 10, cy + 63}, {cx + 14, cy + 32}}, ink);
            auto dim = [&](Point a, Point b, std::string name, std::string key) {
                unsigned c = highlight == key ? accent : ink;
                arrow(a, b, c, highlight == key ? 3 : 1.5);
                double tx = (a.x + b.x) / 2;
                double ty = key == "draftMeters" ? b.y + 17 : key == "lengthMeters" ? b.y + 18 : a.y - 18;
                label({tx - 56, ty - 12, tx + 56, ty + 12}, tr(name), 14, c);
            };
            dim({cx - a * .58, cy - 74}, {cx - a * .58, cy + 15}, "Air draft", "airDraftMeters");
            dim({cx + a * .56, cy + 36}, {cx + a * .56, cy + 66}, "Draft", "draftMeters");
            dim({cx - a, cy + 110}, {cx + a, cy + 110}, "Length", "lengthMeters");
            return;
        }
        double b = width * .23, l = std::min((bottom - top) * .4, b * 2.4);
        boat = {cx - b, cy - l, cx + b, cy + l};
        paint.add(OverlayScreenPath{{{cx, cy - l},
                                     {cx + b * .77, cy - l * .65},
                                     {cx + b, cy - l * .22},
                                     {cx + b * .8, cy + l},
                                     {cx - b * .8, cy + l},
                                     {cx - b, cy - l * .22},
                                     {cx - b * .77, cy - l * .65}},
                                    true},
                  {accent, card, 3}, 2);
        line({{cx, cy - l}, {cx, cy + l}}, ink, 1);
        line({{cx - b, cy}, {cx + b, cy}}, ink, 1);
        auto v = profile.vessel();
        if (v.antennaForwardMeters && v.antennaStarboardMeters) {
            double px = cx + std::clamp(*v.antennaStarboardMeters * 2 / v.beamMeters.value_or(1), -1.3, 1.3) * b;
            double py = cy - std::clamp(*v.antennaForwardMeters * 2 / v.lengthMeters.value_or(1), -1.15, 1.15) * l;
            arrow({cx, cy}, {cx, py}, accent, 2);
            arrow({cx, py}, {px, py}, accent, 2);
            paint.add(OverlayScreenPath{widgets::circle({px, py}, 11, 32), true}, {ink, accent, 3}, 4);
        }
    }
    void move(Point p) {
        auto v = profile.vessel();
        if (!v.lengthMeters || !v.beamMeters) {
            message = "Enter length and beam first";
            return;
        }
        auto c = boat.center();
        double a = (c.y - p.y) * *v.lengthMeters / (boat.north - boat.south);
        double b = (p.x - c.x) * *v.beamMeters / (boat.east - boat.west);
        forward = a >= 0;
        starboard = b >= 0;
        confirmed = false;
        j["vessel"]["antennaForwardMeters"] = a;
        j["vessel"]["antennaStarboardMeters"] = b;
    }
    std::string elevationLabel(std::optional<double> elevation) const {
        if (!elevation)
            return tr("Antenna elevation") + "    —";
        if (*elevation == 0)
            return tr("At waterline") + "    " + meters(0.);
        return tr(*elevation > 0 ? "Above waterline" : "Below waterline") + "    " + meters(std::abs(*elevation));
    }
    void editElevation(std::optional<double> elevation) {
        choose(tr("Antenna elevation"), {"Above waterline", "Below waterline", "At waterline", "Unknown elevation"},
               [this, elevation](const std::string &choice) {
                   if (choice == "Unknown elevation" || choice == "At waterline") {
                       if (choice == "Unknown elevation")
                           j["vessel"].erase("antennaElevationMeters");
                       else
                           j["vessel"]["antennaElevationMeters"] = 0.;
                       checkpoint();
                       return;
                   }
                   auto initial = elevation ? std::format("{:.3f}", std::abs(*elevation) / factor()) : "";
                   edit(tr(choice) + " (" + unit() + ")", initial, true,
                        [this, initial, elevation, above = choice == "Above waterline"](const std::string &input) {
                            if (input.empty()) {
                                j["vessel"].erase("antennaElevationMeters");
                                return;
                            }
                            double distance = input == initial && elevation ? std::abs(*elevation) : parse(input) * factor();
                            j["vessel"]["antennaElevationMeters"] = above ? distance : -distance;
                        });
               });
    }
    void antenna() {
        auto v = profile.vessel();
        row(tr(hull ? "Relative to hull" : "Relative to midship"), [this] {
            hull = !hull;
            if (!hull) {
                auto position = profile.vessel();
                forward = position.antennaForwardMeters.value_or(0) >= 0;
                starboard = position.antennaStarboardMeters.value_or(0) >= 0;
            }
        });
        for (bool longitudinal : {true, false}) {
            auto span = longitudinal ? v.lengthMeters : v.beamMeters;
            auto value = longitudinal ? v.antennaForwardMeters : v.antennaStarboardMeters;
            auto key = longitudinal ? "antennaForwardMeters" : "antennaStarboardMeters";
            bool pos = longitudinal ? forward : starboard;
            auto name = tr(longitudinal ? (hull ? (pos ? "Bow" : "Stern") : (pos ? "Forward" : "Aft"))
                                        : (pos ? "Starboard" : "Port"));
            double d = value ? (hull && span ? *span / 2 - (pos ? 1 : -1) * *value : std::abs(*value)) : 0;
            row(name + "   ⇄", [this, longitudinal, key, value] {
                auto &side = longitudinal ? forward : starboard;
                side = !side;
                if (!hull && value)
                    j["vessel"][key] = -*value;
                confirmed = false;
            });
            row(name + "    " + (value && (!hull || span) ? meters(d) : "—"), [this, name, d, value, span, key, pos] {
                if (hull && !span) {
                    message = "Enter length and beam first";
                    return;
                }
                edit(name + " (" + unit() + ")", value ? std::format("{:.3f}", d / factor()) : "", true,
                     [this, key, span, pos](auto s) {
                         if (s.empty())
                             j["vessel"].erase(key);
                         else
                             j["vessel"][key] = offset(parse(s) * factor(), pos, hull ? span : std::nullopt);
                         confirmed = false;
                     });
            });
        }
        row(elevationLabel(v.antennaElevationMeters), [this, height = v.antennaElevationMeters] {
            editElevation(height);
        });
        row(tr("Reset to center"), [this] {
            j["vessel"]["antennaForwardMeters"] = 0.;
            j["vessel"]["antennaStarboardMeters"] = 0.;
        });
        row(tr("Position unknown"), [this] {
            j["vessel"].erase("antennaForwardMeters");
            j["vessel"].erase("antennaStarboardMeters");
        });
    }
    bool hasBase() const {
        return std::ranges::any_of(inventory.packs, [](auto &p) { return p.id == "world-shapes" && !p.outdated; });
    }
    void browse(fs::path dir, bool usb) {
        std::error_code ec;
        dir = fs::absolute(dir);
        while (!fs::is_directory(dir, ec) && dir.has_parent_path() && dir != dir.parent_path())
            dir = dir.parent_path();
        std::vector<fs::path> folders, files;
        for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
            auto p = it->path();
            if (it->is_directory(ec))
                folders.push_back(p);
            else if (usb && utf8(p).ends_with(".manifest.json"))
                files.push_back(p);
        }
        std::ranges::sort(folders);
        std::ranges::sort(files);
        page = 0;
        title = utf8(dir);
        sheet = [this, dir, usb, folders, files] {
            auto select = [this, usb](fs::path p) {
                closeSheet();
                if (usb) {
                    media = p;
                    preview();
                } else {
                    j["storage"]["packDirectory"] = utf8(p);
                    repair = false;
                    inspect();
                }
            };
            row(usb ? "Import all manifests here" : "Use this directory", [select, dir] { select(dir); }, true);
            row("Enter path", [this, select, dir] {
                edit("Path", utf8(dir), false, [select](auto s) {
                    if (!s.empty())
                        select(path(s));
                });
            });
            row("↑   " + utf8(dir.parent_path()), [this, dir, usb] { browse(dir.parent_path(), usb); });
#ifdef _WIN32
            for (char drive = 'A'; drive <= 'Z'; ++drive) {
                fs::path root = std::string(1, drive) + ":/";
                std::error_code ec;
                if (fs::is_directory(root, ec) && dir.root_path() != root)
                    row(utf8(root), [this, root, usb] { browse(root, usb); });
            }
#endif
            for (auto &p : files)
                row(utf8(p.filename()), [select, p] { select(p); });
            for (auto &p : folders)
                row("▸   " + utf8(p.filename()), [this, p, usb] { browse(p, usb); });
        };
    }
    void catalogueRequest() {
        media.clear();
        plan.reset();
        Request available;
        available.action = Action::available;
        jobs.start(config, available, [this](auto &r) {
            catalogue = r;
            remote = true;
            page = 0;
        });
    }
    Request request() const {
        Request r;
        if (!media.empty()) {
            r.action = Action::installMedia;
            r.media.push_back(media);
        } else {
            r.action = Action::install;
            r.ids.assign(selected.begin(), selected.end());
        }
        r.ensurePortrayal = true;
        r.acceptNoaaAgreement = accepted;
        return r;
    }
    void preview() {
        accepted = false;
        plan.reset();
        if (media.empty() && hasBase() && selected.size() == 1 && !remote && !repair) {
            verify();
            return;
        }
        if (media.empty() && config.network.offline && hasBase()) {
            verify();
            return;
        }
        if (media.empty() && config.network.offline) {
            message = "Choose USB media or reconnect your drive";
            return;
        }
        auto r = request();
        r.preview = true;
        jobs.start(config, r, [this](auto &result) {
            plan = result;
            page = 0;
        });
    }
    void install() {
        verifying = false;
        auto r = request();
        go(4);
        jobs.start(config, r, [this](auto &) { verify(); });
    }
    void verify() {
        verifying = true;
        go(4);
        jobs.start(config, verifyBase(), [this](auto &) {
            jobs.start(config, {}, [this](auto &report) {
                inventory = report;
                if (!hasBase()) {
                    message = "World basemap required";
                    return;
                }
                verified = true;
                go(5);
            });
        });
    }
    void terms() {
        title = "NOAA ENC";
        page = 0;
        auto text = jobs.agreement();
        sheet = [this, text] {
            std::istringstream words(text);
            std::string word, lineText;
            int max = int((right - left) / 11);
            while (words >> word) {
                if (int(lineText.size() + word.size()) > max) {
                    row(lineText);
                    lineText.clear();
                }
                lineText += word + " ";
            }
            if (!lineText.empty())
                row(lineText);
            row(
                "I accept the NOAA ENC terms",
                [this] {
                    accepted = true;
                    closeSheet();
                },
                true);
        };
    }
    void toggle(std::string id) {
        if (!selected.erase(id))
            selected.insert(id);
        plan.reset();
        checkpoint();
    }
    void map() {
        title = "Select on map";
        page = 0;
        sheet = [this] {
            auto l = std::min((right - left) / 2, bottom - top - 62);
            auto cx = w / 2, cy = top + l / 2;
            Bounds area{cx - l, top, cx + l, top + l};
            box(area, card);
            for (auto it = std::begin(land); it != std::end(land);) {
                int count = *it++;
                OverlayScreenPath shape{{}, true};
                for (int i = 0; i < std::abs(count); ++i, it += 2)
                    shape.points.push_back({cx + it[0] * l / 1800, cy - it[1] * l / 1800});
                paint.add(std::move(shape), {0, count > 0 ? color(67, 106, 119) : card, 0}, 2);
            }
            for (auto &p : catalogue.packs)
                if (p.type == "vector" || p.type == "virtual")
                    for (auto &poly : p.coverage)
                        for (auto &ring : poly) {
                            if (ring.size() < 3 || paint.size() > 800)
                                continue;
                            std::vector<Point> points;
                            for (auto xy : ring)
                                points.push_back({cx + xy.x * l / 180, cy - xy.y * l / 180});
                            line(std::move(points), selected.contains(p.id) ? accent : ink, 1.3);
                        }
            label({left, top + l, right, bottom}, "Tap a region to filter charts");
            mapArea = area;
        };
    }
    Bounds mapArea{};
    void mapSelect(Point p) {
        auto c = mapArea.center();
        double scale = 180 / (mapArea.east - c.x);
        auto lon = (p.x - c.x) * scale, lat = (c.y - p.y) * scale;
        std::vector<std::string> found;
        for (auto &pack : catalogue.packs)
            if (pack.type == "vector" || pack.type == "virtual")
                for (auto b : pack.bounds)
                    if (b.west <= lon && lon <= b.east && b.south <= lat && lat <= b.north) {
                        found.push_back(pack.id);
                        break;
                    }
        if (found.empty()) {
            message = "No charts here";
            return;
        }
        choose("Charts", found, [this](auto id) { toggle(id); });
    }
    void packRow(const api::PackInfo &p) {
        auto name = (selected.contains(p.id) ? "✓  "s : "") + p.name;
        if (!p.installedRevision.empty())
            name += p.outdated ? " · incompatible" : p.installedRevision != p.revision ? " · update" : " · installed";
        if (p.offerExpired)
            name += " · expired";
        name += "   " + sizeText(p.compressedBytes) + " / " + sizeText(p.installedBytes) + "   " +
                p.generatedUtc.substr(0, 10);
        if (p.offerExpired || p.installedOnly || !remote)
            row(name);
        else
            row(name, [this, id = p.id] { toggle(id); }, selected.contains(p.id));
    }
    void packs() {
        if (disconnected) {
            row(utf8(directory(config)));
            row("Reconnect and check storage", [this] { inspect(); }, true);
            if (!flags.directory)
                row("Choose a different directory", [this] { browse(directory(config), false); });
            return;
        }
        if (plan) {
            auto &p = *plan;
            row("Download   " + sizeText(p.downloadBytes) + "      Install   " + sizeText(p.installationBytes));
            row("Temporary   " + sizeText(p.temporaryBytes) + "      Available   " + sizeText(p.availableBytes));
            bool fits = p.installationBytes + p.temporaryBytes + (16 << 20) < p.availableBytes;
            row(fits ? "Remaining   " + sizeText(p.availableBytes - p.installationBytes)
                     : "Not enough space. Change storage or selection.");
            if (p.requiresNoaaAgreement)
                row(accepted ? "NOAA terms accepted" : "Read NOAA terms", [this] { terms(); }, accepted);
            row("Change selection", [this] {
                plan.reset();
                media.clear();
            });
            return;
        }
        row(tr("World basemap") + (hasBase() ? "   ✓   Installed" : "   ✓   Required") + "    ·    " +
            sizeText(inventory.availableBytes) + " free");
        if (remote) {
            for (const auto &p : catalogue.packs)
                if (p.id == "world-shapes")
                    row(p.name + "   " + sizeText(p.compressedBytes) + " / " + sizeText(p.installedBytes) + "    " +
                        p.generatedUtc.substr(0, 10));
        }
        if (!config.network.offline)
            row(tr("Browse catalogue"), [this] { catalogueRequest(); }, !remote && !hasBase());
        row(tr("USB    ·    Import pack or directory"), [this] {
#ifdef _WIN32
            browse(directory(config), true);
#else
            browse("/media",true);
#endif
        });
        if (!flags.directory)
            row(tr("Storage") + "    ·    " + utf8(directory(config)), [this] { browse(directory(config), false); });
        else
            row(utf8(directory(config)));
        if (hasBase())
            row("Verify installation", [this] { verify(); });
        if (repair && !inventory.packs.empty() &&
            std::ranges::any_of(inventory.packs, [](auto &p) { return p.id == "world-shapes"; }))
            row("Remove damaged basemap…", [this] {
                choose("Remove basemap and reinstall?", {"Remove world-shapes"}, [this](auto) {
                    Request r;
                    r.action = Action::remove;
                    r.ids = {"world-shapes"};
                    jobs.start(config, r, [this](auto &) { inspect(); });
                });
            });
        if (repair)
            row("Reconnect and check storage", [this] { inspect(); });
        if (remote) {
            row("Search    ·    " + search, [this] {
                edit("Country or region", search, false, [this](auto s) {
                    search = lower(s);
                    page = 0;
                });
            });
            row("Select on map", [this] { map(); });
        }
        std::map<std::string, std::vector<const api::PackInfo *>> groups;
        for (auto &p : catalogue.packs) {
            if (p.id == "world-shapes")
                continue;
            if (!search.empty() &&
                lower(p.name + " " + p.id + " " + p.collection + " " + p.region).find(search) == std::string::npos)
                continue;
            if (p.id == "world-3d" || p.id == "tides-currents")
                packRow(p);
            else
                groups[p.collection.empty() ? "Regional charts" : p.collection].push_back(&p);
        }
        for (auto &[name, items] : groups) {
            row((expanded.contains(name) ? "−   " : "+   ") + name, [this, name] {
                if (!expanded.erase(name))
                    expanded.insert(name);
            });
            if (!expanded.contains(name) && search.empty())
                continue;
            if (remote)
                row("Select all charts   ·   " + name, [this, items] {
                    for (auto p : items)
                        if ((p->type == "vector" || p->type == "virtual") && !p->offerExpired && !p->installedOnly)
                            selected.insert(p->id);
                });
            for (auto p : items)
                packRow(*p);
        }
        row("SSD or NVMe recommended for larger collections on Raspberry Pi");
    }
    void progress() {
        auto events = jobs.snapshot();
        double fraction = 0;
        int count = 0;
        for (auto &[id, e] : events) {
            fraction += e.overallFraction.value_or(0);
            count += e.stage == Stage::installed;
        }
        if (!events.empty()) {
            double ratio = fraction / events.size();
            box({left, top + 44, right, top + 51}, card);
            if (ratio > 0)
                box({left, top + 44, left + (right - left) * ratio, top + 51}, accent);
            row(std::format("{:.0f}%     ·     {} / {} installed", 100 * fraction / events.size(), count,
                            events.size()),
                {}, true);
            for (auto &[id, e] : events) {
                row(id + "    " + tr(stages[int(e.stage)]) +
                    std::format("    {:.0f}%", 100 * e.overallFraction.value_or(0)));
                if (e.stage == Stage::downloading || e.stage == Stage::extracting) {
                    if (e.bytesToDownload)
                        row(sizeText(e.bytesDownloaded) + " / " + sizeText(e.bytesToDownload) + "   ·   " +
                            sizeText(e.bytesPerSecond) + "/s   " +
                            (e.remaining ? std::to_string(e.remaining->count()) + " s" : ""));
                    row("Extracted    " + sizeText(e.bytesExtracted) + " / " + sizeText(e.bytesToExtract));
                }
            }
        }
        if (!jobs.task) {
            if (!jobs.error.empty())
                row("Details", [this] {
                    title = "Installation details";
                    page = 0;
                    sheet = [this] {
                        std::istringstream input(jobs.error);
                        std::string part, text;
                        while (input >> part) {
                            if (text.size() + part.size() > (right - left) / 11) {
                                row(text);
                                text.clear();
                            }
                            text += part + " ";
                        }
                        row(text);
                    };
                });
            row("Verify basemap and continue without failed extras", [this] { verify(); });
            row("Change selection or import USB", [this] { go(3); });
        }
    }
    void summary() {
        auto v = profile.vessel();
        int regional = 0, terrain = 0;
        bool tides = false;
        for (auto &p : inventory.packs) {
            regional += p.type == "vector" || p.type == "virtual";
            terrain += p.type == "terrain";
            tides |= p.id == "tides-currents";
        }
        row(tr("World basemap") + "   ✓     " +
                std::format("{} charts   ·   {} relief   ·   Tides {}", regional, terrain, tides ? "✓" : "—"),
            {}, true);
        if (!regional)
            row(tr("No detailed nautical charts installed."));
        row(j["vessel"].value("name", "—") + "   ·   " + meters(v.lengthMeters) + " × " + meters(v.beamMeters));
        row(tr("Draft") + "   " + meters(v.draftMeters) + "     " + tr("Air draft") + "   " + meters(v.airDraftMeters));
        auto side = [this](auto d, auto pos, auto neg) {
            return d ? meters(std::abs(*d)) + " " + tr(*d < 0 ? neg : pos) : "—";
        };
        row("GPS   " + side(v.antennaForwardMeters, "Forward", "Aft") + "   " +
            side(v.antennaStarboardMeters, "Starboard", "Port"));
        row("GPS   ·   " + elevationLabel(v.antennaElevationMeters));
        row(std::string(ui::language()) + "   ·   " + j["network"].value("mode", ""));
        auto &loc = j["startup"];
        row(tr("World overview"), [this] { j["startup"] = {{"world", true}}; }, loc.value("world", false));
        for (auto key : {"latitude", "longitude"}) {
            auto value = loc.contains(key) ? std::format("{:.6f}", loc.at(key).get<double>()) : "";
            row("Home port   ·   "s + key + "   " + value, [this, key, value] {
                edit(key, value, true, [this, key](auto s) {
                    double limit = key == "latitude"s ? 85 : 180;
                    j["startup"][key] = parse(s, -limit, limit);
                    j["startup"]["world"] = false;
                });
            });
        }
        for (auto &p : inventory.packs)
            if ((p.type == "vector" || p.type == "virtual") && !p.bounds.empty()) {
                row("Center   ·   " + p.name, [this, b = p.bounds.front()] {
                    j["startup"] = {{"latitude", (b.south + b.north) / 2}, {"longitude", (b.east + b.west) / 2}};
                });
            }
    }
    void finish() {
        auto v = profile.vessel();
        if (bool(v.antennaForwardMeters) != bool(v.antennaStarboardMeters)) {
            go(2);
            message = "Enter both distances or select Position unknown";
            return;
        }
        if (outside(v) && !confirmed) {
            choose("Outside hull", {"Confirm external antenna"}, [this](auto) {
                confirmed = true;
                finish();
            });
            return;
        }
        auto &loc = j["startup"];
        if (loc.contains("latitude") != loc.contains("longitude")) {
            message = "Enter both coordinates";
            return;
        }
        Profile saved = profile;
        saved.data["setup"] = {{"completed", true}, {"wizardVersion", 1}};
        saved.save(file);
        profile = std::move(saved);
        quit = finished = true;
    }
    void next() {
        if (step == 2 || step == 1) {
            auto v = profile.vessel();
            if (step == 2 && bool(v.antennaForwardMeters) != bool(v.antennaStarboardMeters)) {
                message = "Enter both distances or select Position unknown";
                return;
            }
            if (outside(v) && !confirmed) {
                choose("Outside hull", {"Confirm external antenna"}, [this](auto) {
                    confirmed = true;
                    next();
                });
                return;
            }
        }
        if (single && step < 3) {
            refresh();
            if (ready(config))
                finish();
            else
                go(3);
            return;
        }
        if (step == 3) {
            if (disconnected) {
                inspect();
                return;
            }
            if (!plan) {
                checkpoint();
                preview();
                return;
            }
            auto &p = *plan;
            if (p.requiresNoaaAgreement && !accepted) {
                terms();
                return;
            }
            if (p.installationBytes + p.temporaryBytes + (16 << 20) >= p.availableBytes) {
                message = "Insufficient space";
                return;
            }
            install();
            return;
        }
        if (step == 4) {
            page = 0;
            step = 3;
            preview();
            return;
        }
        if (step == 5) {
            if (verified)
                finish();
            return;
        }
        if (step == 6) {
            refresh();
            if (!ready(config)) {
                go(3);
                return;
            }
            finish();
            return;
        }
        go(step + 1);
    }
    void draw(Point size) {
        begin(size);
        mapArea = {};
        if (commit) {
            keyboard();
            return;
        }
        double x = left, width = right - left;
        auto header = sheet ? title : tr(titles[step]);
        auto info = jobs.error.empty() ? message : jobs.error;
        if (jobs.task)
            info = tr(jobs.task->operation.state() == api::OperationState::paused ? "Paused" : "Working…");
        if (step == 0 && flags.network && info.empty() && !sheet)
            info = config.network.offline     ? "Offline for this session"
                   : config.network.packsOnly ? "Packs only for this session"
                                              : "Online for this session";
        if (step == 3 && disconnected)
            info = "Reconnect storage or choose a directory";
        if (step == 4 && verifying && jobs.task && jobs.task->operation.state() != api::OperationState::paused)
            info = tr("Verifying") + "   ·   " + tr("World basemap") + " + IHO";
        if (step == 3 && repair && info.empty())
            info = "Repair installation";
        if (step == 3 && info.empty() && !plan && !sheet)
            info = std::to_string(selected.size()) + " selected";
        if (step == 2 && !sheet && info.empty() && outside(profile.vessel()))
            info = "Outside vessel dimensions";
        if (step == 2 && !sheet && info.empty() && !profile.vessel().antennaForwardMeters)
            info = tr("Position unknown");
        if (!sheet && step < 6)
            header = std::to_string(step + 1) + " / 6     " + header;
        label({left, 2, right, 43}, header, 23, accent);
        if (sheet) {
            auto show = sheet;
            show();
        } else
            switch (step) {
            case 0:
                welcome();
                break;
            case 1:
            case 2: {
                auto dx = std::min(320., width * .39);
                diagram(rtl ? right - dx : x, dx);
                if (!rtl)
                    x += dx;
                width -= dx;
                if (step == 1)
                    boatFields();
                else
                    antenna();
                break;
            }
            case 3:
                packs();
                break;
            case 4:
                progress();
                break;
            case 5:
                summary();
                break;
            case 6:
                row(
                    tr("Setup Wizard"),
                    [this] {
                        single = false;
                        go(0);
                    },
                    true);
                for (int i = 0; i < 4; ++i)
                    row(tr(titles[i]), [this, i] {
                        single = true;
                        go(i);
                    });
                break;
            }
        list(x, width);
        if (pages > 1)
            info += std::format("{}{} / {}", info.empty() ? "" : "    ·    ", page + 1, pages);
        label({left, 41, right, 74}, info, 15);
        if (sheet) {
            footer(tr("Back"), [this] { closeSheet(); }, "", {});
            return;
        }
        if (jobs.task) {
            controls.clear();
            auto op = jobs.task->operation;
            bool paused = op.state() == api::OperationState::paused;
            footer(
                tr("Cancel"), [op] { op.cancel(); }, paused ? "Resume" : "Pause",
                step == 4 && (paused || op.capabilities().pause) ? Click([op, paused] {
                    if (paused)
                        (void)op.resume();
                    else
                        (void)op.pause();
                })
                                                                 : Click{});
            return;
        }
        std::string advance = step == 5                           ? tr("Start Chartplotter")
                              : step == 6 || (single && step < 3) ? tr("Save")
                              : step == 4                         ? tr("Retry")
                              : step == 3                         ? (plan ? tr("Install") : tr("Check selection"))
                                                                  : tr("Next");
        footer(
            step == 0 || step == 6 ? tr("Cancel") : tr("Back"),
            [this] {
                if (step == 0 || step == 6) {
                    if (profile.complete()) {
                        profile = Profile::read(file);
                        refresh();
                        if (ready(config))
                            finished = true;
                    } else
                        checkpoint();
                    quit = true;
                    return;
                }
                if (step == 3 && plan) {
                    plan.reset();
                    media.clear();
                    return;
                }
                go(single ? 6 : step >= 4 ? 3 : step - 1);
            },
            advance, [this] { next(); });
    }
    void input(SDL_Event e) {
        if (e.type == SDL_QUIT) {
            checkpoint();
            quit = true;
            return;
        }
        if (e.type == SDL_TEXTINPUT && commit) {
            buffer += e.text.text;
            return;
        }
        if (e.type == SDL_MOUSEWHEEL) {
            turn(e.wheel.y > 0 ? -1 : 1);
            return;
        }
        if (e.type == SDL_KEYDOWN) {
            auto key = e.key.keysym.sym;
            if (commit) {
                if (key == SDLK_BACKSPACE)
                    erase();
                if (key == SDLK_RETURN || key == SDLK_KP_ENTER || key == SDLK_ESCAPE)
                    finishEdit(key != SDLK_ESCAPE);
                return;
            }
            if (key == SDLK_ESCAPE) {
                if (sheet)
                    closeSheet();
                else if (jobs.task)
                    jobs.task->operation.cancel();
                else if (step == 0 || step == 6) {
                    checkpoint();
                    quit = true;
                } else
                    go(step >= 4 ? 3 : step - 1);
            }
            if (key == SDLK_RIGHT || key == SDLK_PAGEDOWN)
                turn(1);
            if (key == SDLK_LEFT || key == SDLK_PAGEUP)
                turn(-1);
            if (!controls.empty()) {
                int n = int(controls.size());
                if (key == SDLK_TAB || key == SDLK_DOWN)
                    focus = (focus + 1) % n;
                if (key == SDLK_UP)
                    focus = (focus + n - 1) % n;
                if (key == SDLK_RETURN || key == SDLK_SPACE) {
                    auto call = controls[focus >= 0 && focus < n ? focus : n - 1].click;
                    focus = -1;
                    call();
                }
            }
            return;
        }
        bool touch = e.type == SDL_FINGERDOWN || e.type == SDL_FINGERMOTION || e.type == SDL_FINGERUP;
        bool down = e.type == SDL_FINGERDOWN || e.type == SDL_MOUSEBUTTONDOWN;
        bool up = e.type == SDL_FINGERUP || e.type == SDL_MOUSEBUTTONUP;
        if (!touch && !down && !up && e.type != SDL_MOUSEMOTION)
            return;
        Point p = touch                       ? Point{w * e.tfinger.x, h * e.tfinger.y}
                  : e.type == SDL_MOUSEMOTION ? Point{double(e.motion.x), double(e.motion.y)}
                                              : Point{double(e.button.x), double(e.button.y)};
        if (down) {
            message.clear();
            if (!commit && !sheet && step == 2 && widgets::contains(boat, p)) {
                drag = true;
                move(p);
            } else if (!commit && sheet && widgets::contains(mapArea, p))
                mapSelect(p);
            else
                activate(p);
        } else if (drag)
            move(p);
        if (up)
            drag = false;
    }
};
} // namespace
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
    SDL_SetWindowMinimumSize(window.get(), 480, 480);
    auto scale = [&] {
        int width, height;
        SDL_GetWindowSize(window.get(), &width, &height);
        float dpi{};
        SDL_GetDisplayDPI(std::max(0, SDL_GetWindowDisplayIndex(window.get())), &dpi, nullptr, nullptr);
        setWindowScale(window.get(),
                       std::min({job.uiScale.value_or(automaticWindowScale({double(width), double(height)}, dpi)),
                                 width / 480., height / 480.}));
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
    if (job.configuration.portrayal.palette == api::Palette::night) {
        ui.bg = color(32, 14, 21);
        ui.card = color(60, 29, 34);
        ui.accent = color(244, 126, 99);
        ui.ink = color(237, 167, 146);
    } else if (job.configuration.portrayal.palette == api::Palette::dusk) {
        ui.bg = color(14, 21, 35);
        ui.ink = color(239, 212, 183);
        ui.accent = color(136, 186, 185);
    }
    const bool trace = std::getenv("BBN_STATUS_TRACE") != nullptr;
    int lastStep = -1;
    bool dirty = true;
    while (!ui.quit) {
        if (ui.jobs.poll())
            dirty = true;
        if (dirty) {
            ui.draw(windowSize(window.get()));
            if (ui.focus >= 0 && ui.focus < int(ui.controls.size()))
                ui.paint.box(ui.controls[ui.focus].area, {ui.ink, 0, 3}, 6, 8);
            auto rejected =
                engine->rendering().presentation()->applyUiBatch(ui.block.replace(std::move(ui.paint))).rejected;
            if (!rejected.empty())
                throw std::runtime_error("Unable to display setup controls");
            engine->processEvents();
            auto frame = engine->rendering().renderFrame();
            if (!frame)
                throw std::runtime_error(frame.error().message);
            dirty = !frame.value();
            if (trace && !dirty && !ui.jobs.task && lastStep != ui.step) {
                // Report ready pages without exposing vessel details or file paths.
                std::clog << "Setup status | " << titles[ui.step] << '\n' << std::flush;
                lastStep = ui.step;
            }
        }
        SDL_Event event{};
        if (SDL_WaitEventTimeout(&event, dirty ? 16 : 200)) {
            if (event.type == SDL_MOUSEMOTION && !ui.drag)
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
        } else
            dirty |= bool(ui.jobs.task);
    }
    return ui.finished;
}
} // namespace chart::app::setup
