/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "../ui/viewer_ui.hpp"
#include "host.hpp"
#include "config/profile.hpp"
#include "passage_demo.hpp"
#ifdef CHART_API_CHART_QUERIES
#include "../ui/route/planner.hpp"
#endif
#include <SDL_vulkan.h>
#include <iostream>
#include <utility>

namespace chart::app {
namespace {
namespace host = chart_api::chart::sdl;
// Returns the sizes that remain relative to the new scale of the window.
FittedMagnification applyMagnification(SDL_Window* window, const Magnification& magnification, double displayScale) {
    int width{}, height{};
    SDL_GetWindowSize(window, &width, &height);
    const auto fitted = fitMagnification(magnification, displayScale, {double(width), double(height)});
    setWindowScale(window, fitted.window);
    return fitted;
}

struct ViewerState {
    const host::SessionOptions& options;
    const std::unique_ptr<SDL_Window, decltype(&SDL_DestroyWindow)>& window;
    Interaction& interaction;
    ViewerUi& ui;
    ViewerLayers& layers;
    host::MapSession& session;
    navigation::NavigationState* feed;
    PassageDemo* demo;
    double displayScale, symbolScale, automaticScale;
    bool& dirty = session.dirty;
    bool& moved = session.moved;
    bool& originalRaster = session.originalRaster;
    bool running = true, settings=false;
    bool typingByTouch = false;
    std::optional<ManOverboardMark> seenMark;
    ManOverboardMark lastMark{}; // The one to save, or to remove once it has ended.
    bool markPending = false;    // The disk may not agree yet.
    std::chrono::steady_clock::time_point nextMarkSave{};
    static constexpr std::chrono::seconds markRetry{2};
#ifdef CHART_API_CHART_QUERIES
    RoutePlanner planner{};
    bool planInput(const SDL_Event& event, Point size) {
        const auto mods = event.type == SDL_KEYDOWN ? event.key.keysym.mod : SDL_GetModState();
        if (ui.menuOpen() || planner.typing() || !(mods & KMOD_CTRL)) return false;
        if (event.type == SDL_KEYDOWN && !(mods & KMOD_ALT)) return false;
        auto& engine=interaction.engine();
        if (event.type==SDL_KEYDOWN && !event.key.repeat) {
            auto key=event.key.keysym.sym;
            if (key==SDLK_q) ui.openRoutes(engine);
            else if (key==SDLK_l) planner.restore(engine);
            else if (key==SDLK_ESCAPE) planner.clear(engine);
            else if (key==SDLK_TAB || key==SDLK_s) return planner.review(engine,key==SDLK_s);
            else if (key==SDLK_o) planner.ownship(engine);
            else if (key==SDLK_p || key==SDLK_m) planner.choose(engine,key==SDLK_p);
            else if (key==SDLK_LEFT || key==SDLK_RIGHT || key==SDLK_i || key==SDLK_g)
                planner.inspect(engine,key==SDLK_LEFT?-1:key==SDLK_RIGHT?1:0,key==SDLK_g);
            else if (key==SDLK_BACKSPACE) planner.edit(engine, RoutePlanner::Edit::removeLast);
            else if (key==SDLK_z) planner.edit(engine, RoutePlanner::Edit::undo);
            else if (key==SDLK_y) planner.edit(engine, RoutePlanner::Edit::redo);
            else if (key==SDLK_r) planner.edit(engine, RoutePlanner::Edit::reverse);
            else if (key==SDLK_v) planner.edit(engine, RoutePlanner::Edit::validate);
            else if (key==SDLK_e) planner.edit(engine, RoutePlanner::Edit::useRoute);
            else if (key==SDLK_RETURN) {
                auto p=toGeographic(interaction.view().center);
                planner.mark(engine,{p.latitude,p.longitude},mods&KMOD_SHIFT);
            } else return false;
        } else if (event.type==SDL_MOUSEBUTTONDOWN && event.button.button==SDL_BUTTON_LEFT && size.x>0 && size.y>0) {
            const auto view=chart::presentationView(interaction.view(),layers.display);
            auto p=toGeographic(ChartCoordinates(view,size,size).projectedAtScreen({double(event.button.x),double(event.button.y)}));
            planner.mark(engine,{p.latitude,p.longitude},SDL_GetModState()&KMOD_SHIFT);
        } else return false;
        return true;
    }
#endif
    bool handleDisplayInput(const SDL_Event& event) {
        if (event.type != SDL_KEYDOWN || event.key.repeat)
            return false;
        const auto key = event.key.keysym.sym;
        if (key == SDLK_o && options.allowOriginal) {
            originalRaster = !originalRaster;
            session.showOriginal(originalRaster);
            std::clog << "KAP display " << (originalRaster ? "original" : "filtered when available") << '\n';
        } else if (key == SDLK_u) {
            constexpr std::array next{chart::SoundingUnit::feet, chart::SoundingUnit::fathoms,
                                      chart::SoundingUnit::metres};
            layers.display.soundingUnit = next[static_cast<std::size_t>(layers.display.soundingUnit)];
        } else if (key == SDLK_d && !session.official()) {
            constexpr std::array next{chart::DeclutterMode::overview, chart::DeclutterMode::full,
                                      chart::DeclutterMode::standard};
            layers.display.visibility.mode = next[static_cast<std::size_t>(layers.display.visibility.mode)];
        } else {
            return false;
        }
        session.display(layers.display, layers.providers);
        dirty = true;
        return true;
    }

    void closeSafetyInput() {
        if (!session.safetyInput)
            return;
        session.safetyInput.reset();
        SDL_StopTextInput();
        dirty = true;
    }

    bool handleSafetyInput(const SDL_Event& event) {
        const auto key = event.type == SDL_KEYDOWN ? event.key.keysym.sym : SDLK_UNKNOWN;
        if (session.safetyAvailable() && (key == SDLK_F7 || key == SDLK_F8) && !event.key.repeat) {
            ui.weather.cancelPathEntry();
            session.safetyInput = key == SDLK_F7 ? SafetyField::contour : SafetyField::depth;
            session.safetyText.clear();
            session.safetyError.clear();
            if (!typingByTouch)
                SDL_StartTextInput();
        } else if (!session.safetyInput) {
            return false;
        } else if (event.type == SDL_TEXTINPUT) {
            for (const char character : std::string_view(event.text.text)) {
                if (session.safetyText.size() < 20 && ((character >= '0' && character <= '9') || character == '.')) {
                    session.safetyText.push_back(character);
                }
            }
            session.safetyError.clear();
        } else if (key == SDLK_ESCAPE) {
            closeSafetyInput();
        } else if (key == SDLK_BACKSPACE) {
            if (!session.safetyText.empty())
                session.safetyText.pop_back();
            session.safetyError.clear();
        } else if (key == SDLK_RETURN || key == SDLK_KP_ENTER) {
            try {
                const auto field = *session.safetyInput;

                session.applySafety(field, session.safetyText);
                closeSafetyInput();
            } catch (const std::invalid_argument& failure) {
                session.safetyError = failure.what();
            }
        } else if (key == SDLK_UNKNOWN) {
            return false;
        }
        dirty = true;
        return true;
    }

#ifdef CHART_API_CHART_QUERIES
    void showFound(const ObjectSearch::Target& found) {
        auto view = interaction.view();
        view.center = toProjected(found.position);
        const bool rescaled = std::exchange(view.metersPerPixel, found.metersPerPixel) != found.metersPerPixel;
        interaction.track(view);
        ui.releaseManOverboard();
        ui.suspendFollow();
        if (rescaled && ui.piano().releaseReference())
            session.updateActiveCharts();
        ui.invalidate(true);
        moved = true;
    }
#endif

    [[nodiscard]] double rasterEnlargement() const { return windowScale(window.get()) / automaticScale; }

    [[nodiscard]] double homeEnlargement(const chart::View& home) const {
        return chart::showsRasterCharts(home, layers.display) ? rasterEnlargement() : 1;
    }

    // Fit the magnification to the window, which may have a new size.
    void magnify() {
        const auto before = windowScale(window.get());
        const auto fitted = applyMagnification(window.get(), layers.magnification, displayScale);
        session.setSymbols(fitted.symbols);
        ui.setButtonScale(fitted.buttons);
        const bool rescaled = windowScale(window.get()) != before;
        if (std::exchange(symbolScale, fitted.symbols) == fitted.symbols && !rescaled)
            return;
        if (rescaled) {
            // Positions of a drag are in the old logical pixels.
            interaction.cancelGesture();
            interaction.rescale();
        }
        ui.invalidate(true);
        dirty = true;
    }

    void saveMagnification(const Magnification& before, bool everySize) {
        if (options.batchMode)
            return;
        const auto& directory = options.configuration.storage.cacheDirectory;
        const auto& after = layers.magnification;
        try {
            // Another viewer can have saved since this one started.
            const auto saved = readMagnification(directory).value_or(Magnification{});
            writeMagnification(directory, everySize ? after : rememberedMagnification(saved, before, after));
        } catch (const std::exception& failure) {
            std::cerr << "Could not save the magnification: " << failure.what() << '\n';
        }
    }

    // The mark outlives a crash or a power cut. A slow disk must not hold up its
    // panel, so this comes after the frame. A full disk gets another chance.
    void keepManOverboard(bool closing = false) {
        if (options.batchMode)
            return;
        const auto& mark = ui.manOverboard().mark();
        const bool changed = mark != seenMark;
        if (changed) {
            if (!seenMark)
                closeSafetyInput();
            if (mark)
                lastMark = *mark;
            seenMark = mark;
            markPending = !demo;
            std::clog << "Man overboard | " << (mark ? describe(*mark) : "ended") << std::endl;
        }
        const auto now = std::chrono::steady_clock::now();
        if (!markPending || (!changed && !closing && now < nextMarkSave))
            return;
        const auto& directory = options.configuration.storage.cacheDirectory;
        try {
            if (mark)
                writeManOverboard(directory, lastMark);
            else
                removeManOverboard(directory, lastMark);
            markPending = false;
        } catch (const std::exception& failure) {
            if (changed)
                std::cerr << "Could not save the man overboard mark: " << failure.what() << '\n';
            nextMarkSave = now + markRetry;
        }
    }

    void restoreManOverboard() {
        seenMark = readManOverboard(options.configuration.storage.cacheDirectory);
        if (!seenMark)
            return;
        lastMark = *seenMark;
        ui.restoreManOverboard(lastMark);
    }

    void handle(SDL_Event event) {
        if (event.type == SDL_WINDOWEVENT)
            magnify();
        toLogicalPixels(event, windowScale(window.get()));
        dispatch(event);
        typingByTouch = true;
        while (const auto typed = ui.takeInput())
            dispatch(*typed);
        typingByTouch = false;
    }

    void dispatch(const SDL_Event& event) {
        if (!options.batchMode && !ui.menuOpen() && event.type==SDL_KEYDOWN && event.key.keysym.sym==SDLK_F6) {
            settings=true;
            running=false;
            return;
        }
        // Keep diagnostics reachable while a modal panel owns key input.
        const auto size = windowSize(window.get());
        if (event.type == SDL_KEYDOWN && event.key.keysym.sym == SDLK_F9 && !event.key.repeat) {
            const auto [x, y] = mousePosition();
            session.inspectVisibility({x - size.x * 0.5, size.y * 0.5 - y});
            dirty = true;
            return;
        }
#ifdef CHART_API_HAS_FEATURE_DATABASE
        if (event.type == SDL_MOUSEMOTION && ui.contexts && !options.touchCrosshair && !event.motion.state) {
            const auto view = chart::presentationView(interaction.view(), layers.display);
            if (size.x > 0 && size.y > 0) {
                const auto p = ChartCoordinates(view, size, size)
                                   .projectedAtScreen({double(event.motion.x), double(event.motion.y)});
                ui.contexts->submit(chart_api::chart::Context::cursor,
                                    std::abs(p.y) <= worldWidth / 2 ? std::optional{toGeographic(p)} : std::nullopt);
            }
        }
#endif
        if (ManOverboard::shortcut(event))
            closeSafetyInput();
        else if (!ui.menuOpen() && handleSafetyInput(event))
            return;
#ifdef CHART_API_CHART_QUERIES
        if (planInput(event,size)) { dirty=true;return; }
#endif
        if (event.type == SDL_WINDOWEVENT && event.window.event == SDL_WINDOWEVENT_FOCUS_LOST)
            dirty = true;
        const auto magnification = layers.magnification;
        const auto input = ui.handle(event, size, interaction);
#ifdef CHART_API_CHART_QUERIES
        if (auto p=std::exchange(planner.locate,{})) {
            auto view=interaction.view();
            view.center=toProjected({p->longitude,p->latitude});
            interaction.track(view);
            ui.suspendFollow();
            ui.invalidate(true);
            moved=true;
        }
        if (const auto found = ui.search.takeTarget()) showFound(*found);
#endif
        session.display(layers.display, layers.providers);
        const bool everySize = input == ViewerUi::Action::magnified;
        if (everySize || layers.magnification != magnification) {
            magnify();
            saveMagnification(magnification, everySize);
        }
        if (input != ViewerUi::Action::none) {
            if (input == ViewerUi::Action::providersChanged) {
                session.providersChanged();
            } else if (input == ViewerUi::Action::quiltChanged) {
                moved = true;
                session.updateActiveCharts();
            }
            dirty = true;
            return;
        }
        if (handleDisplayInput(event)) {
            ui.invalidate(false);
            return;
        }
        const auto previousView = interaction.view();
        const auto previousScale = interaction.view().metersPerPixel;
        switch (const auto action = interaction.handle(event); action) {
        case Interaction::Action::quit:
            running = false;
            break;
        case Interaction::Action::palette:
            session.cyclePalette();
            dirty = true;
            break;
        case Interaction::Action::resize:
            session.resize();
            ui.invalidate(true);
            dirty = true;
            break;
        case Interaction::Action::navigate:
            ui.releaseManOverboard();
            if (previousView.center != interaction.view().center)
                ui.suspendFollow();
            if (previousView.rotation != interaction.view().rotation ||
                (event.type == SDL_KEYDOWN && event.key.keysym.sym == SDLK_r))
                ui.orientation.mode =
                    interaction.view().rotation == 0 ? navigation::Mode::north : navigation::Mode::manual;
            ui.piano().cancel();
            if ((previousScale != interaction.view().metersPerPixel ||
                 (event.type == SDL_KEYDOWN && event.key.keysym.sym == SDLK_HOME)) &&
                ui.piano().releaseReference())
                session.updateActiveCharts();
            ui.invalidate(true);
            moved = true;
            [[fallthrough]];
        case Interaction::Action::redraw:
            dirty = true;
            break;
        case Interaction::Action::pick:
        case Interaction::Action::nextPick:
        case Interaction::Action::clearPick:
        case Interaction::Action::associations:
            ui.handlePick(action, interaction.pickPosition(), interaction.pickedByFinger());
            dirty = true;
            break;
        case Interaction::Action::none:
            break;
        }
    }

    void pumpEvents() {
        SDL_Event event{};
        const bool visible = (SDL_GetWindowFlags(window.get()) & SDL_WINDOW_MINIMIZED) == 0;
        if (!visible) interaction.engine().weather().pause();
        if (!dirty || !visible) {
            auto clock = visible ? ui.manOverboard().wait() : std::nullopt;
            if (markPending)
                clock = std::min<std::chrono::milliseconds>(clock.value_or(markRetry), markRetry);
            auto wait = session.waitMilliseconds(visible, ui.nightShown());
            if (visible && (feed || ui.orientation.moving))
                wait = ui.orientation.moving ? 16 : 40;
#ifdef CHART_API_CHART_QUERIES
            if (planner.pending()) wait=std::min(50,wait.value_or(50));
            else if (planner.reviewing()) wait=std::min(1000,wait.value_or(1000));
            if (ui.search.waiting()) wait=std::min(30,wait.value_or(30));
#endif
            if (visible && ui.packsWaiting())
                wait = std::min(wait.value_or(200), 200);
            if (clock)
                wait = std::min(wait.value_or(4000), int(clock->count()));
            if (wait) {
                if (SDL_WaitEventTimeout(&event, *wait))
                    handle(event);
            } else if (SDL_WaitEvent(&event))
                handle(event);
            else
                throw std::runtime_error(SDL_GetError());
        }
        while (SDL_PollEvent(&event))
            handle(event);
    }
    void run() {
        while (running) {
            interaction.engine().processEvents();
#ifdef CHART_API_CHART_QUERIES
            dirty |= planner.finish(interaction.engine());
            dirty |= ui.search.tick();
            if (const auto found = ui.search.takeTarget()) showFound(*found);
#endif
            keepManOverboard();
            session.beginFrame();
            pumpEvents();
            interaction.engine().processEvents();
            if (!running)
                break;
            dirty |= ui.pollPacks();
            dirty |= ui.updateInspection();
            if (demo)
                demo->advance();
            if (!options.batchMode || demo)
                dirty |= ui.tick(interaction, feed, moved);
            session.display(layers.display, layers.providers);
            session.advance();
            if (SDL_GetWindowFlags(window.get()) & SDL_WINDOW_MINIMIZED)
                continue;
            if (ui.water) {
                const bool broad = options.broad;
                std::optional<GeoPoint> boat;
                if (auto pos = ui.vessel.state.position;
                    pos && ui.fix != navigation::Fix::lost && ui.fix != navigation::Fix::stale)
                    boat = GeoPoint{pos->longitude, pos->latitude};
                // Station requests are small. They wait for gestures and
                // visible chart work, but not for chart read-ahead, which
                // can keep the loader busy for the whole session.
                ui.water->request(toGeographic(interaction.view().center),
                                  !options.noTides && (broad || layers.tides || layers.geoPanel),
                                  !options.noCurrents && (broad || layers.currents || layers.geoPanel),
                                  !interaction.navigating() && session.readyForStations(),
                                  ui.water->evaluationOnly() ? std::nullopt : boat);
            }

            if (session.present())
                return;
        }
        SDL_HideWindow(window.get());
        keepManOverboard(true);
        session.close();
    }
};

} // namespace

namespace {

// SDL window units to the inch, or zero when the display does not say.
double reportedDensity(int display) {
    float density{};
    return SDL_GetDisplayDPI(display, &density, nullptr, nullptr) == 0 ? density : 0;
}

bool smallDisplay(const SDL_Rect& usable) {
    return std::min(usable.w, usable.h) < 600 ||
           handheldDisplay({double(usable.w), double(usable.h)}, reportedDensity(0));
}

double displayScale(SDL_Window* window) {
    const auto display = std::max(0, SDL_GetWindowDisplayIndex(window));
    SDL_Rect bounds{};
    int width{}, drawable{};
    SDL_GetWindowSize(window, &width, nullptr);
    SDL_Vulkan_GetDrawableSize(window, &drawable, nullptr);
    if (SDL_GetDisplayBounds(display, &bounds) != 0 || width <= 0 || drawable <= 0)
        return 1;
    // A scaled desktop draws several pixels in each unit.
    return automaticWindowScale({double(bounds.w), double(bounds.h)}, reportedDensity(display) * width / drawable);
}

// Some phones report a touchscreen as a mouse, and others only when it is first
// touched. Nobody uses a mouse on a display this small.
TouchMode touchModeOn(SDL_Window* window, double scale, TouchMode requested) {
    SDL_Rect bounds{};
    if (requested != TouchMode::automatic ||
        SDL_GetDisplayBounds(std::max(0, SDL_GetWindowDisplayIndex(window)), &bounds) != 0)
        return requested;
    return std::min(bounds.w, bounds.h) / scale < 500 ? TouchMode::on : requested;
}

} // namespace

bool show(chart_api::chart::sdl::SessionPlan plan, navigation::NavigationState* feed,
          setup::Profile* profile, const std::filesystem::path& routePreview, const WeatherOptions& weather) {
    const auto& options = plan.settings;
    const Sdl sdl;
    int width = options.width;
    int height = options.height;
    Uint32 flags = SDL_WINDOW_VULKAN | SDL_WINDOW_ALLOW_HIGHDPI | SDL_WINDOW_RESIZABLE;
    SDL_Rect usable{};
    if (!options.explicitSize && SDL_GetDisplayUsableBounds(0, &usable) == 0) {
        if (smallDisplay(usable)) {
            // Phones and small panels have no room to spare for a border around the chart.
            width = std::max(160, usable.w);
            height = std::max(160, usable.h);
            flags |= SDL_WINDOW_MAXIMIZED;
        } else {
            width = std::min(width, std::max(160, usable.w - 32));
            height = std::min(height, std::max(160, usable.h - 48));
        }
    }
    using Window = std::unique_ptr<SDL_Window, decltype(&SDL_DestroyWindow)>;
    Window window(
        SDL_CreateWindow("BBN Chartplotter", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, width, height, flags),
        SDL_DestroyWindow);
    if (!window) {
        throw std::runtime_error(SDL_GetError());
    }
    std::optional<PassageDemo> demo;
    if (options.overlayDemo) {
        demo.emplace(options.batchMode);
        feed = demo->feed();
        SDL_SetWindowTitle(window.get(), "BBN Chartplotter | Simulated passage");
    }

    const auto batchMode = options.batchMode;
    const auto automaticScale = batchMode || options.uiScale ? 1 : displayScale(window.get());
    const auto scale = options.uiScale.value_or(automaticScale);
    const auto magnification = options.magnification;
    const auto fitted = applyMagnification(window.get(), magnification, scale);
    SDL_SetWindowMinimumSize(window.get(), 160, 160);
    Interaction interaction(window.get(), options.home, options.exactView, options.fixedSnapshot, options.savedHome,
                            options.rotation, options.tilt, options.reliefEnabled, options.reliefStyle,
                            options.configuration);
    const bool rasterHome = plan.startsOnRaster(interaction.view(), windowSize(window.get()));
    if (rasterHome)
        interaction.setHomeEnlargement([&](const chart::View&) { return windowScale(window.get()) / automaticScale; },
                                       true);
    auto session = plan.open(interaction.engine(), window.get(), fitted.symbols, automaticScale);
    weather.apply(interaction.engine());
    const auto inspectEvent = SDL_RegisterEvents(1);
    if (inspectEvent == static_cast<Uint32>(-1))
        throw std::runtime_error("Could not register ENC inspection events");
    chart_api::chart::Inspector inspector(
        interaction.engine().rendering(), options.pickTolerance,
        [inspectEvent] {
            SDL_Event event{};
            event.type = inspectEvent;
            SDL_PushEvent(&event);
        },
        options.profile);

    ViewerLayers layers{options.display, options.providers, options.reliefStyle};
    layers.graticule = options.graticule;
    layers.graticuleFrame = options.graticuleFrame;
    layers.nightShadow = options.nightShadow;
    layers.magnification = magnification;
    ViewerUi ui(*interaction.engine().rendering().presentation(), inspector, options.touchCrosshair, layers,
                {.initialProviders = options.providers,
                 .basemapOnly = options.basemapOnly,
                 .localInputs = options.localInputs,
                 .importedCm93 = options.importedCm93,
                 .reliefEnabled = options.reliefEnabled,
                 .offline = options.configuration.network.offline,
                 .customCache = options.customCache},
                touchModeOn(window.get(), scale, options.touchMode), &interaction.engine().storage());
    ui.weather.engine = &interaction.engine();
    const auto weatherEvent = SDL_RegisterEvents(1);
    if (weatherEvent == Uint32(-1)) throw std::runtime_error(SDL_GetError());
    interaction.engine().events().setWakeupCallback([weatherEvent, owner = SDL_ThreadID()] {
        if (SDL_ThreadID() == owner) return;
        SDL_Event event{};
        event.type = weatherEvent;
        SDL_PushEvent(&event);
    });
    auto weatherChange = interaction.engine().events().subscribe<chart_api::chart::WeatherChanged>(
        [&](const auto&) { session->dirty = true; });
    ui.setButtonScale(fitted.buttons);
    ui.suggestPacks=options.configuration.network.packsOnly;
    session->panels = {
        .setHome = [&](Bounds bounds, bool fit) { interaction.setHome(bounds, fit); },
        .invalidate = [&](bool moved) { ui.invalidate(moved); },
        .quilt = [&] { return ui.piano().quilt(); },
        .releaseReference = [&] { return ui.piano().releaseReference(); },
        .setStack = [&](auto stack, const auto& summary,
                        Point center) { ui.piano().setStack(std::move(stack), summary, center); },
        .centerChart = [&](Point point) { return ui.piano().centerChart(point); },
        .waiting = [&] { return ui.waiting(); },
        .wantsStatus = [&] { return ui.wantsStatus(); },
        .menuOpen = [&] { return ui.menuOpen(); },
        .presented = [&] { return ui.presented(); },
        .inspection = [&] { return ui.inspection(); },
        .draw = [&](UiFrame frame, const auto& summary) {
            if (demo)
                demo->draw(interaction.engine(), frame, summary.charts.empty() && !frame.osmBasemap);
            ui.draw(std::move(frame), summary);
        },
        .reportVisibility = [&](const auto& report, Point point) { ui.reportVisibility(report, point); }};
    ViewerState state{options, window, interaction, ui, layers, *session, feed, demo ? &*demo : nullptr,
                      scale, fitted.symbols, automaticScale};
#ifdef CHART_API_CHART_QUERIES
    ui.planner=&state.planner;
    ui.search.connect([&engine = interaction.engine()](const auto& request, std::stop_token stop) {
        return engine.queries().findObjects(request, stop);
    });
    if (!routePreview.empty())
        state.planner.preview(interaction.engine(), routePreview);
#else
    (void)routePreview;
#endif
    if (rasterHome)
        interaction.setHomeEnlargement([&](const chart::View& home) { return state.homeEnlargement(home); }, false);
#ifdef CHART_API_HAS_FEATURE_DATABASE
    if (!options.batchMode) {
        ui.geoEvent = SDL_RegisterEvents(1);
        const auto path = options.configuration.storage.featureDatabase.empty()
                              ? options.configuration.storage.cacheDirectory / "features.sqlite"
                              : options.configuration.storage.featureDatabase;
        if (ui.geoEvent != Uint32(-1)) {
            ui.contexts = &interaction.engine().environment();
            ui.contexts->observeContexts(path, [type = ui.geoEvent] {
                SDL_Event e{};
                e.type = type;
                SDL_PushEvent(&e);
            });
        }
    }
#endif
    if (!options.batchMode && (!options.noTides || !options.noCurrents)) {
        ui.waterEvent = SDL_RegisterEvents(1);
        if (ui.waterEvent != Uint32(-1)) {
            ui.water = &interaction.engine().environment();
            ui.water->observeStations(options.configuration.storage.cacheDirectory,
                                      options.configuration.network.chartsOffline(), options.hydroDays,
                                      options.hydroProvider, [type = ui.waterEvent] {
                                          SDL_Event e{};
                                          e.type = type;
                                          SDL_PushEvent(&e);
                                      });
        }
    }
    if (interaction.view().rotation != 0)
        ui.orientation.mode = navigation::Mode::manual;
    if (!options.batchMode && !demo)
        state.restoreManOverboard();
    if (profile) {
        const std::string terms(interaction.engine().storage().noaaAgreement());
        ui.setAgreement(profile->acceptedNoaa(terms), [profile, terms] {
            profile->acceptNoaa(terms);
            if (!profile->file.empty())
                setup::Profile::rememberNoaa(profile->file, terms);
        });
    }
    if (profile && profile->complete()) {
        ui.setAutoRelief(profile->data.at("setup").value("autoRelief", false));
        auto vessel=profile->vessel();
        interaction.engine().navigation().setVessel(vessel).value();
        ui.vessel.state.lengthMetres=vessel.lengthMeters;
        ui.vessel.state.beamMetres=vessel.beamMeters;
        ui.vessel.state.antennaForwardMetres=vessel.antennaForwardMeters;
        ui.vessel.state.antennaStarboardMetres=vessel.antennaStarboardMeters;
#ifdef CHART_API_CHART_QUERIES
        // Routing treats numeric zero allowances as confirmed. Do not
        // promote blank wizard fields to explicit routing instructions.
        // They only leave more for the boat form of the route editor to ask.
        const auto& margins = profile->data.at("routing");
        const bool complete = vessel.lengthMeters && vessel.beamMeters && vessel.draftMeters &&
            vessel.airDraftMeters && margins.contains("underKeelClearanceMeters") &&
            margins.contains("overheadClearanceMeters");
        const auto type = profile->data.at("vessel").value("type", "");
        state.planner.useBoat(profile->routing(), complete,
            type == "Catamaran" ? route::Hull::catamaran
                : type.empty() || type == "Sailing yacht" || type == "Other" ? route::Hull::sail : route::Hull::motor,
            profile->data.at("units").value("dimensions", "m") == "ft");
#endif
    }
    state.run();
    return state.settings;
}

} // namespace chart::app
