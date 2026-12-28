#include "wizard.hpp"
#include "../../app/setup/installation.hpp"
#include "../../app/setup/cart.hpp"
#include "../../app/setup/progress.hpp"
#include "pack_controls.hpp"
#include "seascape.hpp"
#include "../../ui_widgets/pointer.hpp"
#include "../viewer_interaction.hpp"
#include <bbn/chart/adapters/sdl.hpp>
#include <bbn/chart/language.hpp>
#include <format>
#include <bbn/chart/text_layout.hpp>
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
                                  "Verifying",        "Unpacking",
                                  "Validating",       "Installing",
                                  "Installed",        "Paused",
                                  "Cancelled",        "Failed",
                                  "Ready to install"};
static_assert(std::size(stages) == int(Stage::waitingForInstall) + 1);
std::string tr(std::string_view key) {
    static const std::map<std::string_view, std::pair<std::string_view, std::string_view>> words{
        {"Welcome to BBN Chartplotter", {"Bienvenido a BBN Chartplotter", "Willkommen bei BBN Chartplotter"}},
        {"Charts", {"Cartas", "Karten"}},
        {"Installed", {"Instalado", "Installiert"}},
        {"Starting view", {"Vista inicial", "Startansicht"}},
        {"Choose a starting view", {"Elige la vista inicial", "Startansicht wählen"}},
        {"Add regional charts or keep the basemap.", {"Añade cartas regionales o usa el mapa mundial.", "Regionale Karten hinzufügen oder Weltkarte verwenden."}},
        {"Choose files with the world basemap.", {"Elige archivos con el mapa mundial.", "Dateien mit Weltkarte auswählen."}},
        {"Find charts on this device", {"Buscar cartas en este dispositivo", "Karten auf diesem Gerät suchen"}},
        {"Search", {"Buscar", "Suchen"}},
        {"selected", {"seleccionados", "ausgewählt"}},
        {"Welcome aboard", {"Bienvenido a bordo", "Willkommen an Bord"}},
        {"Set up BBN Chartplotter for your boat.", {"Configura BBN Chartplotter para tu barco.", "BBN Chartplotter für dein Boot einrichten."}},
        {"Skip to charts", {"Ir a las cartas", "Direkt zu Karten"}},
        {"Leave unknown values blank.", {"Deja en blanco lo que no sepas.", "Unbekannte Werte frei lassen."}},
        {"Drag the marker or enter distances.", {"Arrastra el marcador o introduce las distancias.", "Markierung ziehen oder Abstände eingeben."}},
        {"Enter length and beam to use the diagram.", {"Indica eslora y manga para usar el diagrama.", "Für die Grafik Länge und Breite eingeben."}},
        {"Routing settings", {"Ajustes de ruta", "Routeneinstellungen"}},
        {"Units", {"Unidades", "Einheiten"}},
        {"Maritime imperial", {"Imperial náutico", "Nautisch imperial"}},
        {"Maritime fathoms", {"Brazas", "Nautisch in Faden"}},
        {"Custom", {"Personalizado", "Benutzerdefiniert"}},
        {"Offline", {"Sin conexión", "Offline"}},
        {"Online", {"En línea", "Online"}},
        {"Packs only", {"Solo paquetes", "Nur Pakete"}},
        {"Import from files", {"Importar archivos", "Dateien importieren"}},
        {"Saved network mode", {"Modo de red guardado", "Gespeicherter Netzwerkmodus"}},
        {"Use installed charts only", {"Usar solo cartas instaladas", "Nur installierte Karten verwenden"}},
        {"Download packs for offline use", {"Descargar paquetes para usar sin conexión", "Pakete zur Offline-Nutzung herunterladen"}},
        {"Allow live downloads", {"Permitir descargas en directo", "Live-Downloads erlauben"}},
        {"Midship", {"Centro", "Mitte"}},
        {"Hull", {"Casco", "Rumpf"}},
        {"Elevation", {"Elevación", "Höhe"}},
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
        {"Home folder", {"Carpeta personal", "Persönlicher Ordner"}},
        {"External drives", {"Unidades externas", "Externe Laufwerke"}},
        {"Up one folder", {"Subir una carpeta", "Eine Ebene höher"}},
        {"Other folders", {"Otras carpetas", "Andere Ordner"}},
        {"Cannot read this folder", {"No se puede leer esta carpeta", "Ordner nicht lesbar"}},
        {"Show hidden folders", {"Mostrar carpetas ocultas", "Versteckte Ordner zeigen"}},
        {"No charts in this folder", {"No hay cartas en esta carpeta", "Keine Karten in diesem Ordner"}},
        {"Use this folder", {"Usar esta carpeta", "Diesen Ordner verwenden"}},
        {"Default folder", {"Carpeta predeterminada", "Standardordner"}},
        {"Choose a folder", {"Elige una carpeta", "Ordner auswählen"}},
        {"World 3D relief", {"Relieve 3D mundial", "Weltweites 3D-Relief"}},
        {"Tides and currents", {"Mareas y corrientes", "Gezeiten und Strömungen"}},
        {"All charts in this folder", {"Importar todos los paquetes de esta carpeta", "Alle Pakete im Ordner importieren"}},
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
        {"Chart regions", {"Regiones de cartas", "Kartenregionen"}},
        {"Cart", {"Cesta", "Auswahl"}},
        {"Your cart", {"Tu cesta", "Deine Auswahl"}},
        {"Review", {"Revisar", "Prüfen"}},
        {"Installation review", {"Revisar instalación", "Installation prüfen"}},
        {"Include 3D relief", {"Incluir relieve 3D", "3D-Relief hinzufügen"}},
        {"Select on map", {"Elegir en el mapa", "Auf Karte wählen"}},
        {"Add all charts", {"Añadir todas", "Alle hinzufügen"}},
        {"Hold for details", {"Mantén para ver detalles", "Für Details halten"}},
        {"Details", {"Detalles", "Details"}},
        {"Download details", {"Detalles de descarga", "Download-Details"}},
        {"Selected charts", {"Cartas seleccionadas", "Gewählte Karten"}},
        {"Check your charts", {"Revisa tus cartas", "Karten prüfen"}},
        {"Downloading charts", {"Descargando cartas", "Kartendownload"}},
        {"Installing charts", {"Instalando cartas", "Karteninstallation"}},
        {"Almost done", {"Casi listo", "Fast fertig"}},
        {"Estimating time…", {"Calculando…", "Berechne Zeit…"}},
        {"About {} sec left", {"Quedan unos {} s", "Noch ca. {} Sek."}},
        {"About {} min left", {"Quedan unos {} min", "Noch ca. {} Min."}},
        {"About {} h {} min left", {"Quedan unas {} h {} min", "Noch ca. {} Std. {} Min."}},
        {"Choose chart regions", {"Elegir regiones", "Regionen auswählen"}},
        {"File import", {"Importar archivos", "Dateiimport"}},
        {"Installation details", {"Detalles de instalación", "Installationsdetails"}},
        {"Review cart", {"Ver cesta", "Auswahl prüfen"}},
        {"Download queue", {"Descargas", "Downloads"}},
        {"Required", {"Obligatorio", "Erforderlich"}},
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
    if (n >= 1000 && n < 1000000)
        return std::format("{:.0f} KB", n / 1e3);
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
struct Wizard : PackControls {
    Profile &profile;
    Json &j;
    Json lastSaved;
    fs::path file;
    api::JobRequest original;
    Overrides flags;
    api::EngineOptions config;
    Installation jobs;
    int step, columns = 1, chartsBack = 2;
    bool quit{}, finished{}, single{}, accepted{}, hull{}, forward = true, starboard = true, drag{}, shift{}, numeric{},
                                                           repair{}, confirmed{};
    std::string title, buffer, message, search, highlight;
    std::function<void(std::string)> commit;
    std::function<void()> sheet;
    Bounds boat{};
    std::set<std::string> selected;
    bool autoRelief{}, inCart{};
    std::string region, detail;
    std::vector<fs::path> media;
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
        autoRelief = j["setup"].value("autoRelief", false);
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
        j["setup"]["autoRelief"] = autoRelief;
        // Preview, installation and verification share a restart point.
        // Don't sync the profile and its directory again for identical state.
        if (lastSaved != j) {
            profile.save(file);
            lastSaved = j;
        }
    }
    void closeSheet() {
        hold.reset();
        page = detailsPage.value_or(0);
        detailsPage.reset();
        sheet = {};
        message.clear();
    }
    void go(int n) {
        detailsPage.reset();
        closeSheet();
        if (n == 3 && step == 2)
            chartsBack = 2;
        step = n;
        focus = -1;
        jobs.error.clear();
        if (n == 3) {
            verifying = false;
            inspect();
        }
        checkpoint();
    }
    void inspect() {
        plan.reset();
        catalogue = {};
        inCart = false;
        region.clear();
        detail.clear();
        search.clear();
        inventory = {};
        remote = false;
        verified = false;
        media.clear();
        refresh();
        std::error_code ec;
        disconnected = repair && !fs::is_directory(directory(config), ec);
        if (disconnected) {
            message = "Reconnect storage or choose a folder";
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
        const double heading = shallow() ? 60 : 86;
        double actions = h - (shallow() ? 54 : 64);
        double caption = shallow() ? 24 : 32;
        std::string keys = numeric ? "123456789.0-"
                           : shift ? "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789 -_./:"
                                   : "abcdefghijklmnopqrstuvwxyz0123456789 -_./:";
        int cols = numeric ? 3 : shallow() ? 11 : std::clamp(int((right - left) / 48), 6, 11);
        int lines = (int(keys.size()) + cols - 1) / cols;
        double width = (right - left + 4) / cols;
        // Keep the diagram visible on tall phones while entering measurements.
        bool illustrated = narrow() && h >= 568 && numeric && !sheet && (step == 1 || step == 2);
        double space = actions - heading - (illustrated ? 178 : 0);
        double dy = std::min(compact() ? 88. : 74., space / lines);
        double entry = narrow() ? actions - dy * lines : heading;
        double offset = entry - heading;
        if (illustrated) {
            top = 12;
            bottom = offset - 4;
            diagram(left, right - left);
        } else if (narrow()) {
            // Center the value in the space above the keypad.
            offset *= .5;
        }
        label({left, offset, right, offset + caption}, message.empty() ? title : message, 16, message.empty() ? muted() : warning());
        paint.box({left, offset + caption, right, offset + heading - 5}, {accent, card, 1.5}, 1, 8);
        label({left + 10, offset + caption, right - 10, offset + heading - 5}, buffer + "│", 21, ink, false, true);
        for (int i = 0; i < int(keys.size()); ++i) {
            auto x = left + i % cols * width, y = entry + i / cols * dy;
            button({x, y, x + width - 4, y + dy - 4}, keys[i] == ' ' ? "Space" : std::string(1, keys[i]),
                   [this, k = keys[i]] { buffer += k; });
        }
        int n = numeric ? 4 : 5;
        for (int i = 0; i < n; ++i) {
            double dx = (right - left) / n, x = left + i * dx;
            button(
                {x, actions, x + dx - 4, h - (shallow() ? 5 : 8)}, std::array{tr("Cancel"), "⌫"s, "Clear"s, "OK"s, "Aa"s}[i],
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
    void choose(std::string name, std::vector<std::string> choices, std::function<void(std::string)> cb,
                std::string current = {}, bool grid = false) {
        title = name;
        page = 0;
        sheet = [this, choices, cb, current, grid] {
            if (grid)
                columns = std::clamp(int((right - left) / 170), 2, 4);
            for (auto &item : choices)
                row((item == current ? "✓   "s : "") + tr(item), [this, cb, item] {
                    closeSheet();
                    cb(item);
                    checkpoint();
                }, item == current);
        };
    }
    double factor() const { return j.at("units").at("dimensions") == "ft" ? .3048 : 1; }
    std::string unit() const { return j.at("units").at("dimensions").get<std::string>(); }
    std::string meters(std::optional<double> v) const {
        return v ? std::format("{:.2f} {}", *v / factor(), unit()) : "—";
    }
    void customUnits() {
        title = tr("Units");
        page = 0;
        sheet = [this] {
            auto option = [this](std::string key, std::string name, std::vector<std::string> items) {
                auto current = j["units"].value(key, "");
                row(tr(name), [this, key, name, items, current] {
                    choose(tr(name), items, [this, key](auto v) {
                        j["units"][key] = v;
                        customUnits();
                    }, current);
                }, false, current);
            };
            option("dimensions", "Dimensions", {"m", "ft"});
            option("depth", "Depth", {"m", "ft", "fathoms"});
            option("distance", "Distance", {"nm", "km", "mi"});
            option("speed", "Speed", {"kn", "km/h", "mph"});
            option("temperature", "Temperature", {"C", "F"});
        };
    }
    void welcome(double x, double width, std::string info) {
        static const std::vector<std::string> names = {
            "System",   "English", "Español", "Français", "Русский", "Deutsch", "Português",  "Italiano", "Nederlands",
            "Norsk",    "Svenska", "Suomi",   "日本語",   "한국어",  "Polski",  "Українська", "Türkçe",   "العربية",
            "Ελληνικά", "中文",    "فارسی",   "Српски",   "Čeština", "Română",  "Magyar"};
        static const std::vector<std::string> codes = {"auto", "en", "es", "fr", "ru", "de", "pt", "it", "nl",
                                                       "nb",   "sv", "fi", "ja", "ko", "pl", "uk", "tr", "ar",
                                                       "el",   "zh", "fa", "sr", "cs", "ro", "hu"};
        auto language = std::ranges::find(codes, ui::language());
        auto i = language == codes.end() ? 0 : language - codes.begin();
        auto &units = j["units"];
        auto preset = units.value("custom", false) ? "Custom"s : units.value("depth", "") == "fathoms"
                          ? "Maritime fathoms"s : unit() == "ft" ? "Maritime imperial"s : "Maritime metric"s;
        const double height = bottom - top;
        double dy = std::min(102., height * .24), y = bottom - dy * 3;
        bool localized = ui::language() == "en" || ui::language() == "de" || ui::language() == "es";
        double center = (top + y) / 2;
        label({x, center - 36, x + width, center - 2},
              localized ? tr("Welcome aboard") : tr(titles[0]), height > 375 ? 32 : 26, ink, true, true);
        label({x, center + 3, x + width, center + 31},
              !info.empty() ? info : tr(localized ? "Set up BBN Chartplotter for your boat."
                                                  : "Configure your boat and install charts for offline use."),
              16, info.empty() ? muted() : warning(), false, true);

        auto setting = [&](int icon, std::string name, std::string value, Click action) {
            Bounds b{x, y + 3, x + width, y + dy - 6};
            paint.box(b, {edge(), card, 1}, 1, 12);
            double cx = rtl ? b.east - 34 : x + 34, cy = b.center().y;
            if (icon == 0) {
                for (double radius : {12., 5.}) {
                    auto pts = widgets::circle({cx, cy}, 12, 32);
                    for (auto &p : pts)
                        p.x = cx + (p.x - cx) * radius / 12;
                    pts.push_back(pts.front());
                    stroke(std::move(pts), accent, 1.7);
                }
                stroke({{cx - 12, cy}, {cx + 12, cy}}, accent, 1.7);
            } else if (icon == 1) {
                stroke({{cx - 13, cy + 5}, {cx + 5, cy - 13}, {cx + 13, cy - 5},
                        {cx - 5, cy + 13}, {cx - 13, cy + 5}}, accent);
                for (int n : {-8, -3, 2})
                    stroke({{cx + n, cy - 8 - n}, {cx + n + 3, cy - 5 - n}}, accent);
            } else {
                for (double r : {6., 12., 18.}) {
                    std::vector<Point> arc;
                    for (int j = -48; j <= 48; j += 4)
                        arc.push_back(widgets::polar({cx, cy + 9}, j, r));
                    stroke(std::move(arc), accent);
                }
                paint.box({cx - 2, cy + 7, cx + 2, cy + 11}, {0, accent, 0}, 2, 2);
            }
            auto l = x + (rtl ? 36 : 58), r = b.east - (rtl ? 58 : 36);
            label({l, cy - 21, r, cy - 3}, name, 14, muted(), false, true);
            label({l, cy, r, cy + 24}, value, 18, ink, true, true);
            chevron({rtl ? x + 21 : b.east - 21, cy}, true, muted());
            controls.push_back({b, std::move(action)});
            y += dy;
        };
        setting(0, tr("Language"), names.at(i), [this] {
            auto id = j["appearance"].value("language", "auto");
            auto it = std::ranges::find(codes, id);
            choose(tr("Language"), names, [this](auto value) {
                j["appearance"]["language"] = codes[std::ranges::find(names, value) - names.begin()];
                refresh();
            }, it == codes.end() ? "" : names[it - codes.begin()], true);
        });
        auto summary = tr(preset) + "  ·  " + units.value("depth", "");
        if (units.value("depth", "") != unit())
            summary += " / " + unit();
        summary += " / " + units.value("distance", "") + " / " + units.value("speed", "");
        setting(1, tr("Units"), width < 380 && preset != "Custom" ? tr(preset) : summary, [this, preset] {
            choose(tr("Units"), {"Maritime metric", "Maritime imperial", "Maritime fathoms", "Custom"},
                   [this](auto value) {
                       if (value == "Custom") {
                           j["units"]["custom"] = true;
                           customUnits();
                           return;
                       }
                       j["units"] = Profile().data["units"];
                       if (value != "Maritime metric") {
                           j["units"]["dimensions"] = "ft";
                           j["units"]["depth"] = value == "Maritime imperial" ? "ft" : "fathoms";
                       }
                   }, preset);
        });
        setting(2, tr(flags.network ? "Saved network mode" : "Network"), tr(networkMode()), [this] {
            title = tr("Network");
            page = 0;
            sheet = [this] {
                auto option = [this](std::string name, std::string key, std::string detail) {
                    row(tr(name), [this, key] {
                        closeSheet();
                        j["network"]["mode"] = key;
                        refresh();
                        checkpoint();
                    }, networkMode() == name, tr(detail));
                };
                option("Offline", "offline", "Use installed charts only");
                option("Packs only", "packs-only", "Download packs for offline use");
                option("Online", "online", "Allow live downloads");
            };
        });
    }
    std::string networkMode() const {
        auto mode = j["network"].value("mode", "");
        return mode == "packs-only" ? "Packs only" : mode == "offline" ? "Offline" : "Online";
    }
    // Pair the length and beam, or reference and elevation, on short screens.
    bool paired() const { return bottom - top < 264; }
    Bounds slot(double x, double width, int index, int half = -1) const {
        double gap = shallow() ? 4 : 6;
        double pitch = (bottom - top + gap) / (paired() ? 4 : 5);
        if (half >= 0) {
            width = (width - 8) / 2;
            if (half != int(rtl))
                x += width + 8;
        }
        double y = top + index * pitch;
        return {x, y, x + width, y + pitch - gap};
    }
    void boatFields(double x, double width, bool routing = false) {
        if (!routing) {
            auto name = j["vessel"].value("name", "");
            field(slot(x, width, 0, 0), tr("Boat name"), name.empty() ? "—" : name, [this, name] {
                edit(tr("Boat name"), name, false, [this](auto s) { j["vessel"]["name"] = s; });
            });
            auto type = j["vessel"].value("type", "—");
            field(slot(x, width, 0, 1), tr("Type"), type, [this, type] {
                choose("Boat type",
                       {"Sailing yacht", "Motor yacht", "Catamaran", "Motorboat", "Commercial vessel", "Fishing vessel",
                        "Inland vessel", "Other"},
                       [this](auto v) { j["vessel"]["type"] = v; }, type, true);
            });
        }
        static const char *keys[] = {"lengthMeters",
                                     "beamMeters",
                                     "draftMeters",
                                     "airDraftMeters",
                                     "underKeelClearanceMeters",
                                     "overheadClearanceMeters",
                                     "cruisingSpeedKnots"};
        static const char *labels[] = {
            "Length", "Beam", "Draft", "Air draft", "Under-keel clearance", "Overhead clearance", "Cruising speed"};
        for (int i = routing ? 4 : 0; i < (routing ? 7 : 4); i++) {
            auto &section = j[i < 4 ? "vessel" : "routing"];
            auto k = keys[i];
            auto speed = j["units"].value("speed", "kn");
            double conversion = i != 6 ? factor() : speed == "km/h" ? 1 / 1.852 : speed == "mph" ? 1 / 1.150779448 : 1;
            auto value = section.contains(k) ? std::format("{:.3f}", section[k].get<double>() / conversion) : "";
            auto name = tr(labels[i]) + "  (" + (i == 6 ? speed : unit()) + ")";
            auto change = [this, k, i, name, value, conversion] {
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
            };
            auto display = value.empty() ? "—"s : value;
            if (!value.empty()) {
                while (display.ends_with('0'))
                    display.pop_back();
                if (display.ends_with('.'))
                    display.pop_back();
            }
            if (routing)
                row(name, change, highlight == k, display);
            else {
                int index = paired() ? 1 + i / 2 : std::min(3, i + 1);
                int half = paired() || i >= 2 ? i % 2 : -1;
                field(slot(x, width, index, half), name, display, change, highlight == k);
            }
        }
        if (!routing)
            field(slot(x, width, paired() ? 3 : 4), tr("Routing settings"), {}, [this] {
                title = tr("Routing settings");
                page = 0;
                sheet = [this] { boatFields(left, right - left, true); };
            });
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
        unsigned panel = blend(bg, card, 60), grid = blend(panel, ink, 7);
        paint.box({x, top, x + width, bottom}, {edge(), panel, 1}, 1, 12);
        for (double gx = cx - std::floor((width / 2 - 12) / 26) * 26; gx < x + width - 10; gx += 26)
            paint.box({gx, top + 6, gx + 1, bottom - 6}, {0, grid, 0}, 1);
        for (double gy = cy - std::floor((cy - top - 12) / 26) * 26; gy < bottom - 10; gy += 26)
            paint.box({x + 6, gy, x + width - 6, gy + 1}, {0, grid, 0}, 1);
        if (step == 1) {
            double a = width * .39;
            double scale = std::min(1., (bottom - top) / 292.);
            auto y = [cy, scale](double offset) { return cy + offset * scale; };
            paint.add(
                OverlayScreenPath{{{cx - a, cy}, {cx + a, cy}, {cx + a * .63, y(32)}, {cx - a * .8, y(32)}}, true},
                {accent, card, 3}, 2);
            line({{cx, cy}, {cx, y(-105)}}, ink, 2);
            paint.add(OverlayScreenPath{{{cx + 5, y(-92)}, {cx + a * .78, y(-10)}, {cx + 5, y(-14)}}, true},
                      {0, ink, 0}, 2);
            paint.add(OverlayScreenPath{{{cx - 5, y(-94)}, {cx - 5, y(-13)}, {cx - a * .46, y(-10)},
                                         {cx - a * .33, y(-55)}}, true}, {0, blend(card, accent, 65), 0}, 2);
            paint.add(OverlayScreenPath{{{cx, y(-105)}, {cx - 21, y(-100)}, {cx, y(-95)}}, true},
                      {0, warning(), 0}, 2);
            for (int i = -2; i <= 1; ++i)
                paint.box({cx + 14 * i, y(6), cx + 14 * i + 8, y(10)}, {0, ink, 0}, 3, 2);
            line({{cx - a - 8, y(15)}, {cx + a + 8, y(15)}}, accent);
            line({{cx, y(32)}, {cx - 8, y(63)}, {cx + 10, y(63)}, {cx + 14, y(32)}}, ink);
            auto dim = [&](Point a, Point b, std::string name, std::string key) {
                unsigned c = highlight == key ? accent : ink;
                arrow(a, b, c, highlight == key ? 3 : 1.5);
                double tx = std::clamp((a.x + b.x) / 2, x + 56, x + width - 56);
                double gap = scale < 1 ? 12 : 18;
                double ty = key == "airDraftMeters" ? a.y - gap : b.y + gap;
                label({tx - 56, ty - 12, tx + 56, ty + 12}, tr(name), 14, c);
            };
            dim({cx - a * .58, y(-105)}, {cx - a * .58, y(15)}, "Air draft", "airDraftMeters");
            dim({cx + a * .56, y(15)}, {cx + a * .56, y(66)}, "Draft", "draftMeters");
            dim({cx - a, y(110)}, {cx + a, y(110)}, "Length", "lengthMeters");
            return;
        }
        double l = std::min((bottom - top) * .4, width * .65);
        double b = std::min(width * .23, l * .58);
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
        paint.box({cx - b * .55, cy - l * .44, cx + b * .55, cy + l * .42},
                  {edge(), panel, 2}, 2, 12);
        paint.box({cx - b * .52, cy + l * .55, cx + b * .52, cy + l * .85},
                  {edge(), panel, 2}, 2, 6);
        if (narrow()) {
            label({x, cy - 18, cx - b * 1.35, cy + 18}, tr("Port"), 14, muted());
            label({cx + b * 1.35, cy - 18, x + width, cy + 18}, tr("Starboard"), 14, muted());
        }
        if (bottom - top >= 220) {
            label({x, top, x + width, cy - l}, tr("Bow"), 14, muted());
            label({x, cy + l, x + width, bottom}, tr("Stern"), 14, muted());
        }
        line({{cx, cy - l}, {cx, cy + l}}, ink, 1);
        line({{cx - b, cy}, {cx + b, cy}}, ink, 1);
        auto v = profile.vessel();
        if (v.antennaForwardMeters && v.antennaStarboardMeters) {
            double px = cx + std::clamp(*v.antennaStarboardMeters * 2 / v.beamMeters.value_or(1), -1.3, 1.3) * b;
            double py = cy - std::clamp(*v.antennaForwardMeters * 2 / v.lengthMeters.value_or(1), -1.15, 1.15) * l;
            arrow({cx, cy}, {cx, py}, accent, 2);
            arrow({cx, py}, {px, py}, accent, 2);
            paint.add(OverlayScreenPath{widgets::circle({px, py}, 11, 32), true}, {ink, warning(), 3}, 4);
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
    void antenna(double x, double width) {
        auto v = profile.vessel();
        auto reference = paired() ? tr(hull ? "Hull" : "Midship") : tr(hull ? "Relative to hull" : "Relative to midship");
        button(slot(x, width, 0, paired() ? 0 : -1), reference + "    ⇄", [this] {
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
            int index = longitudinal ? 1 : 2;
            button(slot(x, width, index, 0), name + "   ⇄", [this, longitudinal, key, value] {
                auto &side = longitudinal ? forward : starboard;
                side = !side;
                if (!hull && value) {
                    j["vessel"][key] = -*value;
                    checkpoint();
                }
                confirmed = false;
            });
            field(slot(x, width, index, 1), value && (!hull || span) ? meters(d) : "—  " + unit(), {},
                  [this, name, d, value, span, key, pos] {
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
        auto height = v.antennaElevationMeters;
        auto editHeight = [this, height] { editElevation(height); };
        if (paired())
            field(slot(x, width, 0, 1), tr("Elevation"), (height && *height > 0 ? "+"s : ""s) + meters(height), editHeight);
        else
            field(slot(x, width, 3), elevationLabel(height), {}, editHeight);
        button(slot(x, width, paired() ? 3 : 4, 0), tr("Reset to center"), [this] {
            j["vessel"]["antennaForwardMeters"] = 0.;
            j["vessel"]["antennaStarboardMeters"] = 0.;
            checkpoint();
        });
        button(slot(x, width, paired() ? 3 : 4, 1), tr("Position unknown"), [this] {
            j["vessel"].erase("antennaForwardMeters");
            j["vessel"].erase("antennaStarboardMeters");
            checkpoint();
        });
    }
    bool hasBase() const {
        return std::ranges::any_of(inventory.packs, [](auto &p) { return p.id == "world-shapes" && !p.outdated; });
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
        page = 0;
        title = locations ? tr(importing ? "Import from files" : "Choose a folder")
                          : dir.has_filename() ? utf8(dir.filename()) : tr("Other folders");
#ifndef _WIN32
        if (dir == "/media")
            title = tr("External drives");
#endif
        sheet = [this, dir, importing, locations, hidden, ec, folders = std::move(folders), files = std::move(files)] {
            auto select = [this, importing](fs::path p) {
                closeSheet();
                if (importing) {
                    media = {p};
                    preview();
                } else {
                    j["storage"]["packDirectory"] = utf8(p);
                    repair = false;
                    inspect();
                }
            };
            if (locations) {
#ifdef _WIN32
                auto home = _wgetenv(L"USERPROFILE");
#else
                auto home = std::getenv("HOME");
#endif
                if (home && *home)
                    row(tr("Home folder"), [this, root = fs::path(home), importing] { browse(root, importing); });
#ifndef _WIN32
                row(tr("External drives"), [this, importing] { browse("/media", importing); });
                row(tr("Other folders"), [this, importing] { browse("/", importing); });
#endif
            } else {
                if (ec) {
                    row(tr("Cannot read this folder"));
                } else {
                    if (!importing)
                        row(tr("Use this folder"), [select, dir] { select(dir); }, true);
                    else if (files.size() > 1)
                        row(tr("All charts in this folder"), [select, dir] { select(dir); }, true);
                    else if (files.empty() && folders.empty())
                        row(tr("No charts in this folder"));
                    for (auto &[id, p] : files)
                        row(ui::packLabel(id, localPackLabel(id)), [select, p] { select(p); });
                    for (auto &p : folders)
                        row("▸   " + utf8(p.filename()), [this, p, importing] { browse(p, importing); });
                    if (hidden)
                        row(tr("Show hidden folders"), [this, dir, importing] { browse(dir, importing, true); });
                }
                if (dir != dir.parent_path())
                    row("↑   " + tr("Up one folder"), [this, dir, importing] { browse(dir.parent_path(), importing); });
            }
#ifdef _WIN32
            for (char drive = 'A'; drive <= 'Z'; ++drive) {
                fs::path root = std::string(1, drive) + ":/";
                std::error_code ec;
                if (fs::is_directory(root, ec) && dir.root_path() != root)
                    row(utf8(root), [this, root, importing] { browse(root, importing); });
            }
#endif
        };
    }
    void catalogueRequest(bool review = false) {
        media.clear();
        plan.reset();
        Request available;
        available.action = Action::available;
        jobs.start(config, available, [this, review](auto &r) {
            catalogue = r;
            remote = true;
            if (review)
                inCart = true;
            page = 0;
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
            if (remote) {
                r.ids = Cart(catalogue, selected, autoRelief).requestIds();
                r.catalogue = catalogue.catalogue;
            } else {
                r.ids.assign(selected.begin(), selected.end());
                r.matchingTerrain = autoRelief;
            }
        }
        if (plan)
            r.catalogue = plan->catalogue;
        r.ensurePortrayal = true;
        r.acceptNoaaAgreement = accepted;
        return r;
    }
    void preview() {
        accepted = false;
        plan.reset();
        if (media.empty() && hasBase() && selected.size() == 1 && !autoRelief && !remote && !repair) {
            verify();
            return;
        }
        if (media.empty() && config.network.offline && hasBase()) {
            verify();
            return;
        }
        if (media.empty() && config.network.offline) {
            browse({}, true);
            return;
        }
        if (media.empty() && !remote && (selected.size() > 1 || autoRelief)) {
            catalogueRequest(true);
            return;
        }
        if (remote && media.empty()) {
            Cart cart(catalogue, selected, autoRelief);
            if (!cart.unavailable.empty()) {
                inCart = true;
                page = 0;
                message = "Remove unavailable charts or reload the catalogue";
                return;
            }
            if (cart.requestIds().empty()) {
                verify();
                return;
            }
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
        togglePack(selected, id);
        selectionChanged();
    }
    void map() {
        title = "Select on map";
        page = 0;
        sheet = [this] {
            auto l = std::min((right - left) / 2, bottom - top - 62);
            auto cx = w / 2, cy = top + l / 2;
            Bounds area{cx - l, top, cx + l, top + l};
            overview(area);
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
        title = "Charts near this location";
        page = 0;
        sheet = [this, found] {
            Cart cart(catalogue, selected, autoRelief);
            for (auto &id : found)
                if (auto product = cart.find(id))
                    row(
                        packName(*product),
                        [this, id] {
                            closeSheet();
                            detail = id;
                        },
                        selected.contains(id));
        };
    }
    unsigned warning() const { return bg == color(32, 14, 21) ? accent : color(255, 185, 106); }

    void heading(std::string name) {
        const double width = right - left;
        if (!sheet && step < 6) {
            for (int i = 0; i < 6; ++i) {
                double x = left + i * (width + 4) / 6;
                paint.box({x, 8, x + (width + 4) / 6 - 4, 12}, {0, i <= step ? accent : card, 0}, 2, 2);
            }
        }
        text(left + 2, 36, width - 75, name, w < 500 ? 20 : 23);
        label({right - 72, 16, right, 56},
              pages > 1            ? std::format("{} / {}", page + 1, pages)
              : sheet || step == 6 ? ""
                                   : std::format("{} of 6", step + 1),
              14, accent);
    }
    void selectionChanged() {
        plan.reset();
        message.clear();
        checkpoint();
    }
    bool packBack() {
        if (plan) {
            plan.reset();
            media.clear();
        } else if (inCart)
            inCart = false;
        else if (!detail.empty())
            detail.clear();
        else if (!region.empty() || !search.empty()) {
            region.clear();
            search.clear();
        } else if (remote)
            remote = false;
        else
            return false;
        page = 0;
        focus = -1;
        jobs.error.clear();
        message.clear();
        return true;
    }
    std::string status(const api::PackInfo &p, const Cart &cart) const {
        if (packCurrent(p))
            return "Installed";
        if (!packAvailable(p))
            return "Unavailable";
        if (!p.installedRevision.empty())
            return "Update";
        if (p.id == "world-shapes")
            return "Required";
        if (cart.automatic.contains(p.id))
            return "Auto 3D";
        return packProduct(p);
    }
    void steps() {
        static constexpr const char *names[] = {"Welcome", "My boat", "GPS", "Charts", "Install", "Review"};
        double dx = (right - left) / 6;
        for (int i = 0; i < 6; ++i) {
            double x = left + (rtl ? 5.5 - i : i + .5) * dx;
            if (h < 480) {
                paint.box({x - dx / 2 + 2, 5, x + dx / 2 - 2, 9}, {0, i <= step ? accent : edge(), 0}, 1, 2);
                continue;
            }
            if (i < 5) {
                double dir = rtl ? -1 : 1;
                stroke({{x + dir * 22, 26}, {x + dir * (dx - 22), 26}}, i < step ? accent : edge());
            }
            if (i == step)
                paint.box({x - 20, 6, x + 20, 46}, {0, blend(bg, accent, 21), 0}, 1, 20);
            paint.box({x - 15, 11, x + 15, 41}, {i <= step ? accent : edge(), i == step ? accent : bg, 1.5}, 2, 15);
            label({x - 19, 11, x + 19, 41}, step >= 3 && i > chartsBack && i < 3 ? "–" : i < step ? "✓" : std::to_string(i + 1), 15,
                  i == step ? bg : i < step ? accent : muted(), true);
            if (split())
                label({x - dx / 2, 43, x + dx / 2, 68}, tr(names[i]), 14, i <= step ? accent : muted(), i == step);
        }
        top = h < 480 ? 16 : split() ? 76 : 54;
    }

    void selectionPanel(Bounds b, size_t count) {
        bool compact = !split() && b.north - b.south < 100;
        Bounds toggle = b;
        if (compact) {
            toggle.west = b.center().x + 4;
            b.east = toggle.west - 8;
        } else {
            toggle.south = b.north - 46;
            b.north = toggle.south - 8;
        }
        panel(toggle, autoRelief);
        double x = toggle.east - 32, y = toggle.center().y;
        paint.box({x - 21, y - 12, x + 21, y + 12}, {0, autoRelief ? accent : edge(), 0}, 2, 12);
        double knob = x + (autoRelief ? 9 : -9);
        paint.box({knob - 9, y - 9, knob + 9, y + 9}, {0, autoRelief ? bg : ink, 0}, 3, 9);
        label({toggle.west, toggle.south, x - 24, toggle.north}, tr(compact ? "3D relief" : "Include 3D relief"),
              16, autoRelief ? accent : ink, true);
        controls.push_back({toggle, [this] {
                                autoRelief = !autoRelief;
                                page = 0;
                                selectionChanged();
                            }});

        Bounds mapButton = b;
        if (!compact) {
            if (split()) {
                b.south = b.north - 82;
                mapButton.north = b.south - 8;
            } else {
                mapButton.east = b.west + (b.east - b.west) * .34;
                b.west = mapButton.east + 8;
            }
            panel(mapButton);
            Bounds world{mapButton.west + 6, mapButton.south + 4, mapButton.east - 6,
                         mapButton.north - (split() ? 42 : 25)};
            overview(world, nullptr, true);
            label({mapButton.west, world.north, mapButton.east, mapButton.north},
                  tr("Select on map"), split() ? 16 : 14, accent, true);
            controls.push_back({mapButton, [this] {
                                    inCart = false;
                                    map();
                                }});
        }

        panel(b, inCart);
        if (!compact) {
            cartIcon({b.west + 24, b.center().y});
            if (!inCart)
                chevron({b.east - 14, b.center().y}, true, accent);
        }
        double start = b.west + (compact ? 0 : 38), end = b.east - (compact || inCart ? 0 : 18);
        y = b.center().y;
        label({start, y - 25, end, y}, tr("Your cart") + std::format(" ({})", count), 19, ink, true);
        label({start, y, end, y + 24}, tr("Hold for details"), 16, muted());
        detailsArea = b;
        if (!inCart)
            controls.push_back({b, [this] { openCart(); }});
    }

    void openCart() {
        inCart = true;
        page = 0;
    }

    static std::string chartName(const api::PackInfo &p) {
        auto name = packName(p);
        if (p.type == "terrain" && p.id != "world-3d") {
            if (name.ends_with(" 3D"))
                name.resize(name.size() - 3);
            name = "3D · " + name;
        }
        return name;
    }

    void product(const api::PackInfo &p, const Cart &cart, Bounds b, bool review) {
        bool picked = cart.ids.contains(p.id);
        bool locked = p.id == "world-shapes" || cart.automatic.contains(p.id);
        bool editable = !review && !locked && (picked || packAvailable(p));
        bool unavailable = cart.unavailable.contains(p.id);
        unsigned tint = unavailable ? warning() : picked && !review ? accent : ink;
        panel(b, picked && !review && !unavailable);
        double y = b.center().y;
        if (editable) {
            mark({b.west + 24, y}, picked);
            auto hit = b;
            if (!inCart)
                hit.east -= 48;
            controls.push_back({hit, [this, id = p.id] { toggle(id); }});
            b.west += 43;
        } else
            b.west += 8;
        if (!review && !inCart) {
            Bounds info{b.east - 48, b.south, b.east, b.north};
            paint.box({info.center().x - 13, y - 13, info.center().x + 13, y + 13}, {muted(), 0, 1.5}, 2, 13);
            label(info, "i", 17, ink, true);
            controls.push_back({info, [this, id = p.id] {
                                    detail = id;
                                    page = 0;
                                }});
            b.east -= 48;
        }
        auto name = chartName(p);
        if (unavailable || packCurrent(p) || !p.installedRevision.empty() || p.id == "world-shapes") {
            double width = std::min(125., (b.east - b.west) * .37);
            label({b.east - width, b.south, b.east, b.north}, tr(status(p, cart)), 16, unavailable ? warning() : muted());
            b.east -= width;
        }
        double width = b.east - b.west - 12;
        bool narrow = width < 355;
        int lines = b.north - b.south >= 58 && narrow ? 3 : 2;
        auto wrapped = widgets::textPage(name, size_t(width / (narrow ? 8 : 9)), lines, 0);
        if (wrapped.pages > 1 && !wrapped.lines.empty())
            wrapped.lines.back() += "…";
        double dy = lines == 3 ? 18 : 21;
        double start = y - wrapped.lines.size() * dy / 2;
        for (auto &part : wrapped.lines) {
            label({b.west, start, b.east - 2, start + dy}, part, narrow ? 16 : 18, tint, false, true);
            start += dy;
        }
    }

    void productList(Bounds body, const Cart &cart, const std::vector<const api::PackInfo *> &items, bool review = false) {
        tiles(body, int(items.size()), 1, 58, 75, [&](Bounds tile, int i) { product(*items[i], cart, tile, review); });
        if (items.empty())
            label(body, "No matching products", 17);
    }
    bool includesBase() const {
        return hasBase() ||
               (plan && std::ranges::any_of(plan->packs, [](const auto &p) { return p.id == "world-shapes"; }));
    }
    void reviewPacks() {
        auto &r = *plan;
        bool fits = fitsStorage(r);
        auto &source = remote && media.empty() ? catalogue : r;
        Cart cart(source, selected, autoRelief);
        std::vector<const api::PackInfo *> items;
        for (auto &p : r.packs)
            items.push_back(&p);
        std::stable_sort(items.begin(), items.end(),
                         [](auto a, auto b) { return a->id == "world-shapes" && b->id != "world-shapes"; });
        if (items.empty() || items.front()->id != "world-shapes") {
            if (auto base = cart.find("world-shapes"))
                items.insert(items.begin(), base);
            else if (hasBase())
                for (auto &p : inventory.packs)
                    if (p.id == "world-shapes")
                        items.insert(items.begin(), &p);
        }
        Bounds body{left, top, right, bottom};
        packTitle(body, tr("Check your charts"), tr("Details"), [this] { showDetails(); });
        if (!fits || !includesBase()) {
            label({body.west, body.south, body.east, body.south + 32},
                  !fits ? "Not enough space. Remove packs or change drive."
                        : "Choose a folder with the world basemap.",
                  15, warning());
            body.south += 36;
        }
        if (r.requiresNoaaAgreement) {
            button({body.west, body.south, body.east, body.south + 44},
                   accepted ? "✓   NOAA terms accepted" : "Read NOAA terms", [this] { terms(); });
            body.south += 49;
        }
        productList(body, cart, items, true);
    }
    void overview(Bounds area, const api::PackInfo *pack = nullptr, bool markers = false) {
        double cx = area.center().x, cy = area.center().y,
               l = std::min((area.east - area.west) / 2, area.north - area.south);
        box(area, card);
        for (auto it = std::begin(land); it != std::end(land);) {
            int count = *it++;
            OverlayScreenPath shape{{}, true};
            for (int i = 0; i < std::abs(count); ++i, it += 2)
                shape.points.push_back({cx + it[0] * l / 1800, cy - it[1] * l / 1800});
            paint.add(std::move(shape), {0, count > 0 ? blend(card, accent, 65) : card, 0}, 2);
        }
        if (markers) {
            for (auto &p : catalogue.packs) {
                if ((p.type != "vector" && p.type != "virtual") || p.bounds.empty())
                    continue;
                bool chosen = selected.contains(p.id);
                if (!chosen && (inCart || (!region.empty() && region != packRegion(p))))
                    continue;
                auto &extent = *std::ranges::max_element(p.bounds, {}, [](auto b) {
                    return std::abs((b.east - b.west) * (b.north - b.south));
                });
                double lon = (extent.west + extent.east) / 2;
                if (extent.west > extent.east)
                    lon += lon < 0 ? 180 : -180;
                Point at{cx + lon * l / 180, cy - (extent.north + extent.south) * l / 360};
                double radius = std::clamp(l / 34, 1.5, 3.5);
                paint.add(OverlayScreenPath{widgets::circle(at, chosen ? radius * 1.7 : radius, 16), true},
                          {bg, chosen ? warning() : ink, 1}, chosen ? 4 : 3);
            }
        }
        if (!pack)
            return;
        for (auto b : pack->bounds) {
            if (paint.size() > 800)
                break;
            Bounds rect{cx + b.west * l / 180, cy - b.north * l / 180, cx + b.east * l / 180, cy - b.south * l / 180};
            paint.box(rect, {accent, 0, 2}, 3);
            if (rect.east - rect.west < 24)
                icon(rect.center(), "location-generic", 22, accent);
        }
    }
    void productDetails(const api::PackInfo &p, const Cart &cart) {
        bool wide = right - left > 560 || bottom - top < 305;
        double end = wide ? left + (right - left) * .48 : right;
        double y = wide ? bottom : top + std::min(185., (bottom - top) * .50);
        overview({left, top, end, y - 22}, &p);
        label({left, y - 22, end, y}, p.bounds.empty() ? "World overview" : "Approximate coverage", 14, accent);
        double x = wide ? end + 14 : left;
        double start = wide ? top : y + 4;
        double width = right - x;
        int lines = std::clamp(int((bottom - start - 93) / 21), 1, 3);
        auto wrapped = widgets::textPage(packName(p), size_t(width / 9), lines, 0);
        for (auto &line : wrapped.lines) {
            text(x, start + 11, width, line, 17);
            start += 21;
        }
        text(x, start + 14, width,
             packRegion(p) + "   ·   " + packProduct(p) + (cart.relief(p) ? "   ·   3D available" : ""), 15, accent);
        if (bottom - start >= 90 && !p.provider.empty())
            text(x, start + 37, width, p.provider, 16);
        if (bottom - start >= 135 && !p.generatedUtc.empty())
            text(x, start + 64, width, "Published  " + p.generatedUtc.substr(0, 10), 14);
        bool locked = p.id == "world-shapes" || cart.automatic.contains(p.id) || !packAvailable(p);
        if (locked)
            label({x, bottom - 44, right, bottom}, status(p, cart), 16, accent);
        else
            button(
                {x, bottom - 44, right, bottom}, selected.contains(p.id) ? "Remove from cart" : "Add to cart",
                [this, id = p.id] { toggle(id); }, true);
    }
    void browser(const std::string &header) {
        Cart cart(catalogue, selected, autoRelief);
        if (auto p = cart.find(detail); !inCart && p) {
            productDetails(*p, cart);
            return;
        }
        auto [side, body] = panes(h < 510 ? 50 : 128);
        selectionPanel(side, cart.ids.size());
        std::vector<const api::PackInfo *> products;
        std::vector<api::PackInfo> missing;
        if (inCart) {
            missing.reserve(cart.unavailable.size());
            auto append = [&](const auto &id) {
                if (auto p = cart.find(id))
                    products.push_back(p);
                else {
                    auto &item = missing.emplace_back();
                    item.id = id;
                    item.installedOnly = true;
                    products.push_back(&item);
                }
            };
            append("world-shapes"s);
            for (auto &id : cart.ids)
                if (id != "world-shapes")
                    append(id);
            packTitle(body, tr("Selected charts"));
            productList(body, cart, products);
            return;
        }
        std::map<std::string, int> regions;
        for (auto &p : catalogue.packs) {
            auto name = packRegion(p);
            ++regions[name];
            if ((region == name && search.empty()) ||
                (!search.empty() &&
                 lower(name + " " + packRegionKey(p) + " " + packName(p) + " " + p.name + " " +
                       p.id + " " + p.provider).find(search) != std::string::npos))
                products.push_back(&p);
        }
        if (!region.empty() || !search.empty()) {
            std::stable_partition(products.begin(), products.end(), [](auto p) { return p->type != "terrain"; });
            std::vector<std::string> charts;
            for (auto p : products)
                if ((p->type == "vector" || p->type == "virtual") && packAvailable(*p))
                    charts.push_back(p->id);
            if (autoRelief && search.empty()) {
                std::set<std::string> linked;
                for (auto p : products)
                    if (auto child = cart.relief(*p); child && (packAvailable(*p) || packCurrent(*p)))
                        linked.insert(child->id);
                std::erase_if(products, [&](auto p) { return linked.contains(p->id) && !selected.contains(p->id); });
            }
            if (charts.size() > 1)
                packTitle(body, header, tr("Add all charts"), [this, charts] {
                    selected.insert(charts.begin(), charts.end());
                    selectionChanged();
                });
            else
                packTitle(body, header);
            productList(body, cart, products);
            return;
        }
        packTitle(body, header, tr("Search"), [this] {
            edit("Country or region", search, false, [this](auto s) {
                search = lower(s);
                page = 0;
            });
        });
        if (!split() && h < 510) {
            button({body.west, body.south, body.east, body.south + 44}, tr("Select on map"), [this] { map(); });
            body.south += 50;
        }
        if (regions.empty())
            label(body, "No regions available");
        int cols = split() && body.north - body.south < 295 ? 2 : 1;
        tiles(body, int(regions.size()), cols, 44, 75, [&](Bounds tile, int i) {
            auto &[name, n] = *std::next(regions.begin(), i);
            panel(tile);
            double y = tile.center().y;
            icon({tile.west + 21, y}, "location-generic", 19, accent);
            text(tile.west + 40, y, tile.east - tile.west - 100, name, 16);
            label({tile.east - 60, tile.south, tile.east - 20, tile.north}, std::to_string(n), 16, accent, true);
            chevron({tile.east - 14, y}, true, muted());
            controls.push_back({tile, [this, name] {
                                    region = name;
                                    page = 0;
                                }});
        });
    }
    std::string failureText() const {
        auto reason = lower(jobs.error);
        if (!media.empty() && (reason.starts_with("chart files changed") || reason.starts_with("installed revision changed")))
            return "Charts changed. Retry to review them again.";
        if (reason.find("installed revision changed") != std::string::npos)
            return "Charts changed. Go back and reload the catalogue.";
        if (reason.find("space") != std::string::npos || reason.find("disk full") != std::string::npos)
            return "Storage full. Free space or choose another drive.";
        if (reason.find("cancel") != std::string::npos)
            return "Cancelled. Retry to reuse saved data.";
        if (!media.empty() && step == 3)
            return "Could not open these charts. Check the folder.";
        if (reason.find("hash") != std::string::npos || reason.find("checksum") != std::string::npos ||
            reason.find("damaged") != std::string::npos)
            return "Damaged data. Retry to check the files again.";
        if (verifying && step == 4)
            return "Basemap check failed. Go back to repair or retry.";
        if (reason.find("timeout") != std::string::npos || reason.find("network") != std::string::npos ||
            reason.find("http") != std::string::npos || reason.find("connect") != std::string::npos)
            return "Connection failed. Reconnect and retry.";
        return step == 4 ? "Installation stopped. Check storage and retry."
                         : "Check the connection and chart folder, then retry.";
    }
    static std::string remainingTime(std::chrono::seconds duration) {
        auto seconds = duration.count();
        if (seconds < 5)
            return tr("Almost done");
        auto estimate = [](const char *phrase, auto... values) {
            return std::vformat(tr(phrase), std::make_format_args(values...));
        };
        if (seconds <= 55)
            return estimate("About {} sec left", (seconds + 4) / 5 * 5);
        auto minutes = (seconds + 59) / 60;
        if (minutes < 60)
            return estimate("About {} min left", minutes);
        return estimate("About {} h {} min left", minutes / 60, minutes % 60);
    }

    Bounds detailsArea{};
    struct Hold {
        widgets::PointerOwner owner;
        Uint32 start;
    };
    static constexpr Uint32 holdMs = 650;
    std::optional<Hold> hold;
    std::optional<int> detailsPage;

    bool handleHold(const widgets::PointerEvent &event, Uint32 now) {
        using Phase = widgets::PointerEvent::Phase;
        using Step = widgets::PointerOwner::Step;
        if (hold) {
            auto action = hold->owner.follow(event);
            if (action == Step::other)
                return true;
            if (action == Step::lost || !widgets::contains(detailsArea, event.position)) {
                hold.reset();
                return true;
            }
            if (action == Step::up) {
                bool longPress = now - hold->start >= holdMs;
                hold.reset();
                if (longPress)
                    showDetails();
                else
                    activate(event.position);
            }
            return true;
        }
        if (event.phase != Phase::down || !widgets::contains(detailsArea, event.position))
            return false;
        if (event.primary())
            hold = Hold{widgets::PointerOwner(event), now};
        else if (event.button == SDL_BUTTON_RIGHT)
            showDetails();
        return true;
    }

    void showDetails() {
        hold.reset();
        detailsPage = page;
        page = 0;
        focus = -1;
        title = tr(media.empty() ? "Download details" : "Installation details");
        sheet = [this] {
            if (step == 4) {
                BatchProgress batch(jobs.snapshot());
                if (batch.total) {
                    row(sizeText(batch.received) + " / " + sizeText(batch.total), {}, true);
                    row(std::format("{} active   ·   {} queued   ·   {}/s", batch.active, batch.queued, sizeText(batch.rate)));
                }
                for (auto &event : batch.rows) {
                    auto value = tr(stages[int(event.stage)]);
                    if (event.stage == Stage::downloading && event.bytesToDownload)
                        value = sizeText(event.bytesDownloaded) + " / " + sizeText(event.bytesToDownload);
                    else if (event.bytesToExtract)
                        value += "   ·   " + sizeText(event.bytesExtracted) + " / " + sizeText(event.bytesToExtract);
                    row(collectionLabel(event.packId), {}, false, value);
                }
                return;
            }
            auto &source = plan ? *plan : catalogue;
            Cart cart(source, selected, autoRelief);
            row("Download    " + sizeText(plan ? plan->downloadBytes : cart.downloadBytes), {}, true);
            row("On disk    " + sizeText(plan ? plan->installationBytes : cart.installationBytes));
            if (plan)
                row("Peak temporary space    " + sizeText(plan->temporaryBytes));
            row("Available    " + sizeText(source.availableBytes));
            for (auto &p : source.packs)
                if (plan || cart.ids.contains(p.id))
                    row(collectionLabel(p.id) + "   ·   " + sizeText(transferBytes(p)));
        };
    }

    void progress() {
        BatchProgress batch(jobs.snapshot());
        bool paused = jobs.task && jobs.task->operation.state() == api::OperationState::paused;
        double width = right - left;
        auto count = batch.rows.size();
        if (!jobs.task) {
            button({left, top, left + width * .32, top + 44}, "Details", [this] {
                title = "Installation details";
                page = 0;
                sheet = [this] {
                    auto lines = widgets::textPage(jobs.error, size_t((right - left) / 9), 64, 0);
                    for (auto &line : lines.lines)
                        row(line);
                };
            });
            bool baseReady = hasBase() || std::ranges::any_of(batch.rows, [](auto &e) {
                return e.packId == "world-shapes" && e.stage == Stage::installed;
            });
            if (!verifying && baseReady)
                button({left + width * .32 + 6, top, right, top + 44}, "Verify basemap and continue",
                       [this] { verify(); });
            if (!count)
                return;
            top += 50;
        }
        if (!count) {
            label({left, top, right, bottom},
                  verifying ? "Checking world basemap and symbols" : "Preparing chart data…", 18, accent);
            return;
        }
        auto [side, body] = panes(bottom - top >= 360 ? 120 : 80);
        panel(side);
        detailsArea = side;
        unsigned tint = paused ? warning() : accent;
        bool downloading = batch.total && batch.received < batch.total;
        auto c = side.center();
        double height = side.north - side.south;
        double radius = split() ? std::min((side.east - side.west) * .32, (height - 90) / 2.4) : height * .36;
        bool gauge = downloading && radius >= 26;
        if (gauge) {
            if (split())
                c.y -= 41;
            else
                c.x = side.west + radius + 17;
            ring(c, radius, double(batch.received) / batch.total, tint);
        }
        double x = !split() && gauge ? c.x + radius + 10 : side.west + 4;
        double y = split() && gauge ? side.north - 48 : side.center().y;
        auto eta = batch.downloadTime();
        auto activity = paused ? tr("Paused") : !jobs.error.empty() ? tr("Stopped")
                        : eta ? remainingTime(*eta)
                        : downloading ? tr("Estimating time…") : tr(stages[int(batch.rows.front().stage)]);
        label({x, y - 30, side.east - 4, y + 2}, activity, split() ? 21 : 19, tint, true);
        label({x, y + 4, side.east - 4, y + 30}, tr("Hold for details"), 16, muted());
        if (bottom - body.south >= 128)
            packTitle(body, tr(!media.empty() ? "File import" : downloading ? "Downloading charts" : "Installing charts"));
        Cart cart(plan ? *plan : catalogue, selected, autoRelief);
        tiles(body, int(count), 1, 60, 94, [&](Bounds tile, int i) {
            auto &e = batch.rows[i];
            auto p = cart.find(e.packId);
            auto name = p ? chartName(*p) : e.packId == "world-shapes" ? tr("World basemap")
                                                                       : collectionLabel(e.packId);
            auto state = paused && e.stage != Stage::installed && e.stage != Stage::failed ? Stage::paused : e.stage;
            unsigned color = state == Stage::failed || state == Stage::paused ? warning()
                             : state == Stage::queued ? muted() : accent;
            auto description = tr(stages[int(state)]);
            auto ratio = e.overallFraction;
            if (e.stage == Stage::downloading && e.bytesToDownload)
                ratio = double(e.bytesDownloaded) / e.bytesToDownload;
            else if (e.stage == Stage::extracting && e.bytesToExtract)
                ratio = double(e.bytesExtracted) / e.bytesToExtract;
            if (state == Stage::downloading && e.remaining)
                description = remainingTime(*e.remaining);
            panel(tile, state == Stage::downloading || state == Stage::extracting);
            auto percent = state == Stage::installed ? "✓"s : !ratio ? ""s
                           : std::format("{}%", int(std::clamp(*ratio, 0., 1.) * 100));
            double a = tile.west + 12, b = tile.east - 12, mid = tile.center().y;
            double nameWidth = b - a - 60;
            widgets::shortenText(name, size_t(nameWidth / 7.2));
            text(a, mid - 15, nameWidth, name, 17);
            label({b - 60, mid - 26, b + 4, mid - 4}, percent, 18, color, true);
            text(a, mid + 6, b - a, description, 16, ink);
            bar(a, tile.north - 10, b - a, ratio.value_or(0), color, 6);
        });
    }
    void packs() {
        if (disconnected) {
            row("Reconnect and check storage", [this] { inspect(); }, true);
            if (!flags.directory)
                row("Choose another folder", [this] { browse({}, false); });
            return;
        }
        if (!config.network.offline)
            row(tr("Browse catalogue"), [this] { catalogueRequest(); }, !hasBase(), tr("Choose chart regions"));
        row(tr("Import from files"), [this] { browse({}, true); }, config.network.offline && !hasBase(),
            tr("Find charts on this device"));
        auto path = directory(config);
        auto storage = config.storage.packDirectory.empty() ? tr("Default folder") : utf8(path.filename());
        row(tr("Storage"), flags.directory ? Click{} : Click([this] { browse({}, false); }), false, storage);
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
        for (auto &p : inventory.packs)
            if (p.id != "world-shapes")
                row(packName(p) + "   ·   Installed");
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
        if (regional || terrain || tides)
            row(tr("Charts"), {}, true, std::format("{}{}{}", regional, terrain ? " + 3D" : "", tides ? " + tides" : ""));
        auto dimensions = j["vessel"].value("name", tr("My boat")) + "   ·   " + meters(v.lengthMeters) + " × " + meters(v.beamMeters);
        auto drafts = tr("Draft") + "   " + meters(v.draftMeters) + "     " + tr("Air draft") + "   " + meters(v.airDraftMeters);
        if (v.lengthMeters || v.beamMeters || v.draftMeters || v.airDraftMeters)
            row(dimensions, {}, false, drafts);
        auto side = [this](auto d, auto pos, auto neg) {
            return d ? meters(std::abs(*d)) + " " + tr(*d < 0 ? neg : pos) : "—";
        };
        if (v.antennaForwardMeters || v.antennaStarboardMeters)
            row("GPS", {}, false, side(v.antennaForwardMeters, "Forward", "Aft") + "   " +
                side(v.antennaStarboardMeters, "Starboard", "Port"));
        if (v.antennaElevationMeters)
            row(tr("Antenna elevation"), {}, false, elevationLabel(v.antennaElevationMeters));
        auto &loc = j["startup"];
        auto view = loc.value("world", false) ? tr("World overview") : tr("Choose a starting view");
        if (loc.contains("latitude") || loc.contains("longitude"))
            view = std::format("{}, {}", loc.contains("latitude") ? loc["latitude"].dump() : "—",
                               loc.contains("longitude") ? loc["longitude"].dump() : "—");
        row(tr("Starting view"), [this] {
            title = tr("Starting view");
            page = 0;
            sheet = [this] { startingView(); };
        }, false, view);
    }
    void startingView() {
        auto &loc = j["startup"];
        row(tr("World overview"), [this] {
            j["startup"] = {{"world", true}};
            closeSheet();
            checkpoint();
        }, loc.value("world", false));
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
                row("Center   ·   " + packName(p), [this, b = p.bounds.front()] {
                    j["startup"] = {{"latitude", (b.south + b.north) / 2}, {"longitude", (b.east + b.west) / 2}};
                    closeSheet();
                    checkpoint();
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
            message.clear();
            jobs.error.clear();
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
            if (!fitsStorage(p)) {
                message = "Insufficient space";
                return;
            }
            install();
            return;
        }
        if (step == 4) {
            if (verifying) {
                verify();
                return;
            }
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
    void formLayout(double &x, double &width, const std::string &header, std::string &info) {
        const bool portrait = narrow() || (step == 0 && w < h);
        bool map = step == 3 || step == 5;
        if (info.empty()) {
            if (step == 1)
                info = tr("Leave unknown values blank.");
            if (step == 2)
                info = !profile.vessel().lengthMeters || !profile.vessel().beamMeters
                           ? tr("Enter length and beam to use the diagram.")
                           : tr("Drag the marker or enter distances.");
            if (step == 3 && (!config.network.offline || !hasBase()))
                info = tr(config.network.offline ? "Choose files with the world basemap."
                                                 : "Add regional charts or keep the basemap.");
            if (step == 5 && std::ranges::none_of(inventory.packs, [](const auto &p) {
                    return p.type == "vector" || p.type == "virtual";
                }))
                info = tr("No detailed nautical charts installed.");
        }

        auto illustration = [&](Bounds area) {
            if (step == 0) {
                auto palette = config.portrayal.palette;
                seascape(*this, area, palette == api::Palette::night, palette == api::Palette::dusk);
            } else if (map) {
                panel(area);
                double y = area.center().y;
                auto state = hasBase() ? tr("Installed") : tr("Required");
                if (portrait) {
                    double mid = area.west + width * .38;
                    overview({area.west + 6, area.south + 6, mid, area.north - 6});
                    label({mid, y - 27, area.east, y}, tr("World basemap"), 17, ink, true);
                    label({mid, y, area.east, y + 27}, state, 16, accent);
                } else {
                    overview({area.west + 8, area.south + 56, area.east - 8, area.north - 56});
                    label({area.west, area.south, area.east, area.south + 56}, tr("World basemap"), 19, ink, true);
                    label({area.west, area.north - 56, area.east, area.north}, state, 18, accent, true);
                }
            } else {
                double end = bottom;
                bottom = area.north;
                diagram(area.west, area.east - area.west);
                bottom = end;
            }
        };
        if (!portrait) {
            double dx = width * (step == 0 ? .44 : .38);
            double start = rtl ? right - dx : x;
            illustration({start, top, start + dx, bottom});
            dx += width * (step == 0 ? .045 : .025);
            if (!rtl)
                x += dx;
            width -= dx;
        }
        if (step != 0) {
            double dy = shallow() ? 46 : 56;
            if (info.empty())
                label({x, top, x + width, top + dy}, header, 24, ink, true, true);
            else {
                label({x, top, x + width, top + dy * .48}, header, 22, ink, true, true);
                label({x, top + dy * .46, x + width, top + dy - 3}, info, 16,
                      jobs.error.empty() && message.empty() ? muted() : warning(), false, true);
            }
            top += dy;
        }
        if (portrait) {
            double available = bottom - top;
            double height = step == 0 ? std::min(width, available - 270)
                           : map ? std::min(116., available - 292)
                                 : std::min(300., available - (available >= 430 ? 278 : 220));
            if (height >= (step == 0 ? width * .48 : map ? 66 : 116)) {
                illustration({x, top, right, top + height});
                top += height + 8;
            } else if (map)
                row(tr("World basemap") + "   ·   " + tr(hasBase() ? "Installed" : "Required"));
        }
    }

    void draw(Point size) {
        begin(size);
        columns = 1;
        boat = {};
        detailsArea = {};
        mapArea = {};
        if (commit) {
            keyboard();
            return;
        }
        double x = left, width = right - left;
        auto header = sheet ? title : tr(titles[step]);
        auto info = jobs.error.empty() ? message : jobs.error;
        if (jobs.task && !sheet)
            info = tr(jobs.task->operation.state() == api::OperationState::paused ? "Paused" : "Working…");
        if (step == 0 && flags.network && info.empty() && !sheet)
            info = config.network.offline     ? "Offline for this session"
                   : config.network.packsOnly ? "Packs only for this session"
                                              : "Online for this session";
        if (step == 3 && disconnected)
            info = "Reconnect storage or choose a folder";
        if (step == 4 && verifying && jobs.task && jobs.task->operation.state() != api::OperationState::paused)
            info = tr("Verifying") + "   ·   " + tr("World basemap");
        if (step == 3 && repair && !remote && !plan && info.empty())
            info = "Repair installation";
        if (!jobs.error.empty())
            info = sheet ? "" : failureText();
        if (step == 3 && !sheet && (remote || plan)) {
            header = plan              ? tr("Installation review")
                     : inCart          ? tr("Your cart")
                     : !detail.empty() ? "Chart details"
                     : !search.empty() ? "Search · " + search
                     : region.empty()  ? tr("Chart regions")
                                       : region;
        }
        if (step == 4 && !verifying && jobs.task && !sheet)
            info.clear();
        if (step == 5 && !sheet)
            header = tr(titles[5]);
        if (step == 2 && !sheet && info.empty() && outside(profile.vessel()))
            info = "Outside vessel dimensions";
        bool custom = !sheet && (step == 4 || (step == 3 && (remote || plan)));
        bool dashboard = custom && info.empty() &&
                         ((step == 3 && (plan || inCart || detail.empty())) || (step == 4 && jobs.task));
        bool form = !custom && !sheet && step < 6;
        if (dashboard || form) {
            left = std::max(left, std::min(24., w * .033));
            right = w - left;
            steps();
            if (form) {
                x = left;
                width = right - left;
                formLayout(x, width, header, info);
            }
        } else if (custom)
            top = info.empty() ? 59 : 85;
        if (sheet) {
            auto show = sheet;
            show();
        } else
            switch (step) {
            case 0:
                welcome(x, width, info);
                break;
            case 1:
                boatFields(x, width);
                break;
            case 2:
                antenna(x, width);
                break;
            case 3:
                if (plan)
                    reviewPacks();
                else if (remote)
                    browser(header);
                else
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
        if (!custom && (!form || step > 2))
            list(x, width, columns);
        if (!dashboard && !form) {
            heading(!sheet && step == 3 && remote && !plan && (inCart || detail.empty()) ? tr(titles[3]) : header);
            label({left, 54, right, 82}, info, 15, jobs.error.empty() ? ink : warning());
        }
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
        std::string advance =
            step == 5                           ? tr("Start Chartplotter")
            : step == 6 || (single && step < 3) ? tr("Save")
            : step == 4                         ? tr("Retry")
            : step == 3
                ? (plan ? tr("Install")
                   : disconnected ? tr("Retry")
                   : config.network.offline && !hasBase() ? tr("Import from files")
                   : remote && !inCart
                       ? tr("Review cart")
                       : tr("Review"))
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
                if (step == 3 && packBack())
                    return;
                go(single ? 6 : step >= 4 ? 3 : step == 3 ? chartsBack : step - 1);
            },
            advance, step == 3 && plan && (!fitsStorage(*plan) || !includesBase()) ? Click{} : Click([this] {
                if (step == 3 && remote && !plan && !inCart) {
                    openCart();
                } else
                    next();
            }), tr("Skip to charts"), !single && step < 2 ? Click([this] {
                chartsBack = step;
                go(3);
            }) : Click{});

    }
    void input(SDL_Event e) {
        if (e.type == SDL_WINDOWEVENT && (e.window.event == SDL_WINDOWEVENT_FOCUS_LOST ||
                                         e.window.event == SDL_WINDOWEVENT_SIZE_CHANGED))
            hold.reset();
        if (e.type == SDL_KEYDOWN) {
            hold.reset();
            if (e.key.keysym.sym == SDLK_i && !sheet && !commit && (detailsArea.valid() || (step == 3 && plan))) {
                showDetails();
                return;
            }
        }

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
                } else if (step != 3 || !packBack())
                    go(step >= 4 ? 3 : step == 3 ? chartsBack : step - 1);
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
        if (auto pointer = widgets::pointerEvent(e, {w, h}); pointer && handleHold(*pointer, e.common.timestamp))
            return;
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
        if (up && drag) {
            drag = false;
            checkpoint();
        }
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
    Uint32 lastFrame{};
    while (!ui.quit) {
        if (ui.jobs.poll())
            dirty = true;
        if (ui.hold && SDL_TICKS_PASSED(SDL_GetTicks(), ui.hold->start + Wizard::holdMs)) {
            ui.showDetails();
            dirty = true;
        }
        // Coalesce callbacks from all transfer lanes. Input and terminal
        // state changes still paint immediately, even on a stalled SD card.
        if (ui.jobs.task && ui.jobs.progressChanged() && SDL_GetTicks() - lastFrame >= 200)
            dirty = true;
        if (dirty) {
            lastFrame = SDL_GetTicks();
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
            if (event.type == SDL_MOUSEMOTION && !ui.drag && !ui.hold)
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
} // namespace chart::app::setup
