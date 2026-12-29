#include "panel.hpp"
#include <chart_api/chart/language.hpp>
#include <chart_api/chart/coordinates.hpp>
#include <SDL.h>
#include <algorithm>
#include <format>
#include <cctype>

namespace chart::app {
namespace {
namespace api = chart_api::chart;
namespace fs = std::filesystem;
using ui::tr;
std::string utf8(const fs::path& p) {
    auto s = p.u8string();
    return {reinterpret_cast<const char*>(s.data()), s.size()};
}
bool grib(fs::path p) {
    auto ext = utf8(p.extension());
    std::ranges::transform(ext, ext.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    if (ext == ".gz" || ext == ".bz2") {
        ext = utf8(p.stem().extension());
        std::ranges::transform(ext, ext.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    }
    return ext == ".grb" || ext == ".grib" || ext == ".grb1" || ext == ".grib1" || ext == ".grb2" ||
           ext == ".grib2";
}
} // namespace
void WeatherPanel::list(fs::path path) {
    files.clear();
    page = 0;
    error.clear();
    browse = true;
    std::error_code ec;
    if (path.empty())
        path = fs::current_path(ec);
    directory = path;
    for (fs::directory_iterator it(path, ec), end; !ec && it != end && files.size() < 2048; it.increment(ec)) {
        if (it->is_directory(ec) || grib(it->path()))
            files.push_back(it->path());
    }
    if (ec)
        error = tr("Cannot read directory");
    std::ranges::sort(files);
}
void WeatherPanel::edit(bool on) {
    typing = on;
    if (on)
        SDL_StartTextInput();
    else
        SDL_StopTextInput();
}
void WeatherPanel::open(const fs::path& path) {
#ifdef _WIN32
    if (path.native().starts_with(L"\\\\") || path.native().starts_with(L"//")) {
        error = tr("Local files only");
        return;
    }
#endif
    std::error_code ec;
    if (fs::is_directory(path, ec)) {
        list(path);
        return;
    }
    auto result = engine->weather().open(path);
    if (!result) {
        error = result.error().message;
        return;
    }
    error.clear();
    browse = false;
    directory = path.parent_path();
    expanded = true;
    (void)engine->layers().show(api::Layer::weather);
}
bool WeatherPanel::handle(const SDL_Event& e, Point size) {
    if (!engine)
        return false;
    if (e.type == SDL_KEYDOWN && !e.key.repeat && e.key.keysym.sym == SDLK_F4) {
        expanded = !expanded;
        if (!expanded) {
            browse = false;
            if (typing)
                edit(false);
        }
        return true;
    }
    if (typing) {
        if (e.type == SDL_TEXTINPUT && entry.size() < 4096)
            entry += e.text.text;
        if (e.type == SDL_KEYDOWN) {
            auto k = e.key.keysym.sym;
            if (k == SDLK_BACKSPACE && !entry.empty()) {
                do {
                    auto c = static_cast<unsigned char>(entry.back());
                    entry.pop_back();
                    if ((c & 192) != 128)
                        break;
                } while (!entry.empty());
            } else if (k == SDLK_v && (e.key.keysym.mod & KMOD_CTRL)) {
                if (auto s = SDL_GetClipboardText()) {
                    entry = std::string(s).substr(0, 4096);
                    SDL_free(s);
                }
            } else if (k == SDLK_ESCAPE)
                edit(false);
            else if (k == SDLK_RETURN) {
                edit(false);
                open(std::u8string_view(reinterpret_cast<const char8_t*>(entry.data()), entry.size()));
            }
        }
        if (e.type == SDL_TEXTINPUT || e.type == SDL_KEYDOWN || e.type == SDL_KEYUP)
            return true;
    }
    if (expanded && e.type == SDL_KEYDOWN && e.key.keysym.sym == SDLK_ESCAPE) {
        if (browse)
            browse = false;
        else
            expanded = false;
        return true;
    }
    auto pointer = widgets::pointerEvent(e, size);
    if (!pointer)
        return false;
    auto p = pointer->position;
    if (!owner && !widgets::contains(panel, p))
        cursor = p;
    auto hit = [&](Button& b) {
        auto fraction = std::clamp((p.x - b.box.west) / (b.box.east - b.box.west), 0., 1.);
        b.action(fraction);
    };
    if (owner) {
        auto step = owner->follow(*pointer);
        using Step = widgets::PointerOwner::Step;
        if (step == Step::move && active->slider)
            hit(*active);
        if (step == Step::up || step == Step::lost) {
            if (step == Step::up && (active->slider || widgets::contains(active->box, p)))
                hit(*active);
            owner.reset();
            active.reset();
        }
        if (step != Step::lost)
            return true;
    }
    if (pointer->phase == widgets::PointerEvent::Phase::down && pointer->primary()) {
        for (auto& b : buttons)
            if (widgets::contains(b.box, p)) {
                active = b;
                owner.emplace(*pointer);
                if (b.slider)
                    hit(b);
                return true;
            }
    }
    // A passive mouse move refreshes the cursor sample. Never capture a drag
    // that started on the chart.
    return expanded && context == 1 && pointer->phase == widgets::PointerEvent::Phase::move && !pointer->finger &&
           !pointer->held && !buttons.empty();
}
void WeatherPanel::draw(api::Presentation& renderer, const UiFrame& frame, Bounds area,
                        std::optional<GeoPoint> boat, bool allow) {
    if (!engine)
        return;
    buttons.clear();
    auto& weather = engine->weather();
    auto s = weather.state();
    bool visible = s.inventory && engine->layers().status(api::Layer::weather).requested;
    panel = {};
    if (!allow || (!visible && !expanded) || area.east - area.west < 200) {
        if (!block.empty())
            renderer.applyUiBatch(block.clear());
        return;
    }
    auto paint = block.painter();
    const bool night = frame.palette == ChartPalette::night;
    unsigned ink = night ? 0xffa1aeca : 0xfff9f7ee, accent = night ? 0xff719fc2 : 0xffc4ef65;
    constexpr unsigned bg = 0xf32a2013, button = 0xff493d25, on = 0xff675323;
    double width = std::min(494., area.east - area.west), left = (area.east + area.west - width) / 2;
    double bottom = area.north - 4;
    // Leave the lower left man-overboard control fully exposed in portrait.
    if (left < 70 && !frame.batchMode)
        bottom -= 56;
    const bool multiple = s.times.size() > 1;
    int rows = !expanded ? (multiple ? 2 : 1) : browse ? 8 : !visible ? 2 : 9;
    double row = std::min(39., (bottom - 6) / rows);
    double top = bottom - row * rows;
    panel = {left, top, left + width, bottom};
    paint.box(panel, {0, bg, 0}, 170, 10);
    auto cell = [&](int r, int i, int n) {
        return Bounds{left + 3 + i * width / n, top + r * row + 2, left + (i + 1) * width / n - 3,
                      top + (r + 1) * row - 2};
    };
    auto label = [&](Bounds box, std::string text, unsigned color, double font = 14) {
        paint.text(box.center(), std::move(text), box.east - box.west - 6, font, color, 174);
    };
    auto key = [&](int r, int i, int n, std::string title, std::function<void()> action, bool selected = false) {
        auto box = cell(r, i, n);
        paint.box(box, {0, selected ? on : button, 0}, 171, 6);
        label(box, title, selected ? accent : ink);
        buttons.push_back({box, [action](double) { action(); }});
    };
    auto slider = [&](int r, double value, std::string title, std::function<void(double)> action) {
        auto box = cell(r, 0, 1);
        paint.box(box, {0, button, 0}, 171, 6);
        auto fill = box;
        fill.east = std::lerp(box.west, box.east, value);
        if (fill.east - fill.west > 2)
            paint.box(fill, {0, on, 0}, 172, 4);
        paint.box({fill.east - 2, box.south + 4, fill.east + 2, box.north - 4}, {0, accent, 0}, 173);
        label(box, title, ink);
        buttons.push_back({box, std::move(action), true});
    };
    auto& scale = api::weatherScale(s.field);
    auto stamp = visible ? std::format("{}  {:%Y-%m-%d %H:%M}Z", tr(scale.name), s.valid) : tr("Weather");
    if (visible && !s.times.empty() && s.times.back() < std::chrono::system_clock::now())
        stamp += "  " + tr("Expired");
    if (s.loading)
        stamp += " …";
    auto transport = [&](int r) {
        key(r, 0, 5, "|◀", [this] { engine->weather().first(); });
        key(r, 1, 5, "◀", [this] { engine->weather().previous(); });
        key(
            r, 2, 5, s.playing ? tr("Pause") : tr("Play"),
            [this] {
                auto& w = engine->weather();
                if (w.state().playing)
                    w.pause();
                else
                    w.play();
            },
            s.playing);
        key(r, 3, 5, "▶", [this] { engine->weather().next(); });
        key(r, 4, 5, "▶|", [this] { engine->weather().last(); });
    };
    if (!expanded) {
        key(0, 0, 1, stamp + "  ▲", [this] { expanded = true; });
        if (multiple)
            transport(1);
    } else if (browse) {
        key(0, 0, 3, tr("Back"), [this] {
            browse = false;
            edit(false);
        });
        key(0, 1, 3, tr("Up"), [this] { list(directory.parent_path()); });
        key(0, 2, 3, tr("Path"), [this] {
            entry.clear();
            edit(true);
        });
        if (typing)
            key(
                1, 0, 1, entry + " ▏",
                [this] {
                    edit(false);
                    open(std::u8string_view(reinterpret_cast<const char8_t*>(entry.data()), entry.size()));
                },
                true);
        else
            label(cell(1, 0, 1), error.empty() ? utf8(directory) : error, accent);
        for (int i = 0; i < 5 && size_t(page + i) < files.size(); ++i) {
            auto path = files[page + i];
            std::error_code ec;
            key(2 + i, 0, 1, (fs::is_directory(path, ec) ? "▸ " : "") + utf8(path.filename()), [this, path] {
                edit(false);
                open(path);
            });
        }
        key(7, 0, 2, "◀", [this] { page = std::max(0, page - 5); });
        key(7, 1, 2, "▶", [this] {
            if (size_t(page + 5) < files.size())
                page += 5;
        });
    } else {
        key(0, 0, visible ? 4 : 2, tr("Open"), [this] { list(directory); });
        key(0, visible ? 3 : 1, visible ? 4 : 2, "▼", [this] { expanded = false; });
        auto errorText = error.empty() ? s.diagnostic : error;
        if (errorText.empty() && s.resourceLimited)
            errorText = tr("Weather resource limit");
        if (!visible)
            label(cell(1, 0, 1), errorText.empty() ? s.loading ? tr("Loading") : tr("Open local GRIB") : errorText,
                  accent);
        else {
            key(0, 1, 4, tr("Fit"), [this, b = s.bounds]() mutable {
                if (b.east > 180)
                    b.east -= 360;
                (void)engine->actions().fitBounds(b);
            });
            key(0, 2, 4, tr("Close"), [this] {
                engine->weather().close();
                expanded = false;
            });
            auto next = std::find(s.fields.begin(), s.fields.end(), s.field) - s.fields.begin();
            key(
                1, 0, 2, tr(scale.name) + " · " + std::string(scale.unit),
                [this, f = s.fields[(next + 1) % s.fields.size()]] { (void)engine->weather().setField(f); }, true);
            auto& runs = s.inventory->runs;
            auto run = std::find(runs.begin(), runs.end(), s.run) - runs.begin();
            key(1, 1, 2, std::format("{:%Y-%m-%d %H:%M}Z", s.run.reference),
                [this, r = runs[(run + 1) % runs.size()]] { (void)engine->weather().setRun(r); });
            auto has = [&](auto f) { return std::ranges::find(s.fields, f) != s.fields.end(); };
            bool vector = has(api::WeatherField::wind) || s.field == api::WeatherField::currents;
            bool pressure = has(api::WeatherField::pressure);
            int columns = 1 + int(vector) + int(pressure);
            if (vector)
                key(
                    2, 0, columns, tr("Arrows"),
                    [this] {
                        auto& w = engine->weather();
                        w.setWindArrows(!w.state().windArrows);
                    },
                    s.windArrows);
            if (pressure)
                key(
                    2, int(vector), columns, tr("Isobars"),
                    [this] {
                        auto& w = engine->weather();
                        w.setIsobars(!w.state().isobars);
                    },
                    s.isobars);
            key(2, columns - 1, columns,
                tr(context == 0   ? "Center"
                   : context == 1 ? "Cursor"
                                  : "Own boat"),
                [this] { context = (context + 1) % 3; });
            auto point = ::chart::ChartCoordinates(frame.view, frame.logical, frame.logical)
                             .geoAtScreen(context == 1 ? cursor : Point{frame.logical.x / 2, frame.logical.y / 2});
            if (context == 2 && boat)
                point = *boat;
            auto values = weather.sample({point.latitude, point.longitude});
            auto v = std::ranges::find(values, s.field, &api::WeatherValue::field);
            std::string reading = tr("Unavailable");
            if (v != values.end() && (context != 2 || boat)) {
                reading = std::format("{:.1f} {}", v->value, scale.unit);
                if (v->directionTrue)
                    reading += std::format("  {:.0f}°T", *v->directionTrue);
            }
            label(cell(3, 0, 2), errorText.empty() ? reading : errorText, accent);
            auto legend = cell(3, 1, 2);
            auto middle = legend.center();
            for (int i = 0; i < 24; i++) {
                auto x = [&](int j) { return std::lerp(legend.west, legend.east, j / 24.); };
                paint.box(
                    {x(i), legend.south + 1, x(i + 1), middle.y - 2},
                    {0, api::weatherColor(s.field, std::lerp(scale.low, scale.high, i / 23.), night ? .4 : 1), 0},
                    172);
            }
            paint.text({middle.x, middle.y + 7},
                       std::format("{:g}    {:g}    {:g} {}", scale.low, (scale.low + scale.high) / 2, scale.high,
                                   scale.unit),
                       width / 2 - 8, 12, ink, 174);
            slider(4, s.opacity, std::format("{}  {:.0f}%", tr("Opacity"), s.opacity * 100),
                   [this](double f) { (void)engine->weather().setOpacity(f); });
            auto index = std::ranges::find(s.times, s.valid) - s.times.begin();
            slider(5, double(index) / std::max<size_t>(1, s.times.size() - 1), stamp, [this](double f) {
                auto& w = engine->weather();
                w.pause();
                auto times = w.state().times;
                if (!times.empty())
                    (void)w.seek(times[std::lround(f * (times.size() - 1))]);
            });
            if (multiple) {
                transport(6);
                key(7, 0, 3, std::format("{:g}×", s.speed), [this] {
                    auto& w = engine->weather();
                    auto rate = w.state().speed;
                    (void)w.setPlaybackSpeed(rate == 4 ? .5 : rate * 2);
                });
                key(
                    7, 1, 3, tr("Loop"),
                    [this] {
                        auto& w = engine->weather();
                        w.setLoop(!w.state().loop);
                    },
                    s.loop);
            } else {
                label(cell(6, 0, 1), tr("Single forecast time"), ink);
            }
            label(cell(7, multiple ? 2 : 0, multiple ? 3 : 1),
                  std::format("{:+g} h",
                              std::chrono::duration<double, std::ratio<3600>>(s.valid - s.run.reference).count()),
                  ink);
            label(cell(8, 0, 1),
                  !s.warning.empty() ? s.warning : s.run.center + " · " + utf8(s.inventory->path.filename()) + " · " +
                      std::to_string(s.inventory->messages.size()) + " " + tr("fields"),
                  ink);
        }
    }
    buttons.push_back({panel, [](double) {}});
    if (!renderer.applyUiBatch(block.replace(std::move(paint))).rejected.empty()) {
        buttons.clear();
        panel = {};
    }
}
} // namespace chart::app
