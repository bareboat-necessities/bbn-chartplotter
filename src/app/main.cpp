/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/
#include <chart_api/chart/language.hpp>
#include "cli/arguments.hpp"
#include "host.hpp"
#include "passage_demo.hpp"
#include "../ui/setup/wizard.hpp"
#include <SDL.h>
#include <chart_api/chart/console.hpp>
#include <iostream>
namespace {
namespace api = chart_api::chart;
std::filesystem::path utf8Path(std::string_view name) {
    return std::u8string_view(reinterpret_cast<const char8_t *>(name.data()), name.size());
}

} // namespace
#ifdef CHART_API_CHART_QUERIES
int routeCommand(int, char **);
#endif
int main(int argc, char **argv) {
    try {
        api::initializeRuntime();
#ifdef CHART_API_CHART_QUERIES
        if (argc > 1 &&
            (std::string_view(argv[1]) == "--validate-route" || std::string_view(argv[1]) == "--route-from" ||
             std::string_view(argv[1]) == "--prepare-routing" ||
             std::string_view(argv[1]) == "--prepare-routing-radius" ||
             std::string_view(argv[1]) == "--prepare-routing-cached" ||
             std::string_view(argv[1]) == "--routing-status" || std::string_view(argv[1]) == "--verify-routing"))
            return routeCommand(argc, argv);
#endif
#ifdef _WIN32
        SDL_SetMainReady();
#endif
        chart::ui::selectLanguage();
        std::filesystem::path packDirectory, routePreview;
        namespace setup = chart::app::setup;
        setup::Overrides flags;
        std::filesystem::path file;
        bool force = false, skip = false, online = false, positional = false;
        bool managePacks = false;
        chart::app::WeatherOptions weather;
        int kept = 1;
        for (int i = 1; i < argc; ++i) {
            const std::string_view input(argv[i]);
            const auto arg = input.substr(0, input.find('='));
            if (input == "--")
                positional = true;
            if (positional) {
                argv[kept++] = argv[i];
                continue;
            }
            if (weather.parse(i, argc, argv)) continue;
            if (input == "--setup") {
                force = true;
                continue;
            }
            if (input == "--skip-setup") {
                skip = true;
                continue;
            }
            if (input == "--online") {
                online = true;
                continue;
            }
            if (arg == "--config") {
                if (input == arg && ++i >= argc)
                    throw std::invalid_argument("--config requires a file");
                file = utf8Path(input == arg ? std::string_view(argv[i]) : input.substr(arg.size() + 1));
                if (file.empty())
                    throw std::invalid_argument("--config requires a file");
                continue;
            }
            flags.language |= arg == "--language";
            flags.depth |= arg == "--sounding-units";
#ifdef CHART_API_CHART_QUERIES
            if (arg == "--snapshot-route") {
                if (!routePreview.empty() || (arg.size() == input.size() && ++i >= argc))
                    throw std::invalid_argument("Expected one --snapshot-route GPX file");
                routePreview = utf8Path(arg.size() == input.size() ? std::string_view(argv[i]) : input.substr(arg.size()+1));
                if (routePreview.empty())
                    throw std::invalid_argument("Empty preview route path");
                continue;
            }
#endif
            if (arg == "--packs-dir") {
                flags.directory = true;
                if (arg.size() < input.size())
                    packDirectory = utf8Path(input.substr(arg.size() + 1));
                else {
                    if (++i >= argc)
                        throw std::invalid_argument("--packs-dir requires a directory");
                    packDirectory = utf8Path(argv[i]);
                }
                continue;
            }
            // A viewer setting, not a pack command.
            if (arg == "--packs-only") {
                argv[kept++] = argv[i];
                continue;
            }
            if (arg == "--with-3d" || arg == "--with-shapes" || arg == "--with-tides-currents")
                managePacks = true;
            if (arg.starts_with("--") && arg.find("pack") != arg.npos &&
                (arg.starts_with("--pack-") || arg.ends_with("-pack") || arg.ends_with("-packs") ||
                 arg.find("-pack-") != arg.npos || arg.find("-packs-") != arg.npos))
                managePacks = true;
            argv[kept++] = argv[i];
        }
        argc = kept;
        argv[argc] = nullptr;
        if (!weather.seen.empty() && (weather.file.empty() || managePacks))
            throw std::invalid_argument("Weather options require --grib FILE and cannot manage packs");
        if (managePacks && !routePreview.empty())
            throw std::invalid_argument("Cannot combine a route preview with pack management");
        if (managePacks) {
            auto cache = chart::defaultCacheDirectory();
            api::PackConsole console;
            const auto useDirectory = [&](std::string_view option, const std::filesystem::path &path) {
                const auto text = path.u8string();
                console.viewer += ' ' + std::string(option) + " \"" +
                                  std::string(reinterpret_cast<const char *>(text.data()), text.size()) + '"';
            };
            std::vector<std::string> commands;
            for (int i = 1; i < argc; ++i) {
                const std::string_view input(argv[i]);
                if (input == "--cache-dir") {
                    if (++i >= argc)
                        throw std::invalid_argument("--cache-dir requires a directory");
                    cache = utf8Path(argv[i]);
                    useDirectory("--cache-dir", cache);
                } else if (input.starts_with("--cache-dir=")) {
                    cache = utf8Path(input.substr(input.find('=') + 1));
                    useDirectory("--cache-dir", cache);
                } else if (input == "--packs-only") {
                    console.viewer += " --packs-only";
                } else
                    commands.emplace_back(input);
            }
            if (packDirectory.empty())
                packDirectory = cache / "packs";
            else
                useDirectory("--packs-dir", packDirectory);
            console.viewer.insert(0, "chartplotter");
            if (api::interactiveConsole())
                console.agree = [] {
                    std::cout << "Do you agree? Type yes to install: " << std::flush;
                    std::string answer;
                    std::getline(std::cin, answer);
                    return answer == "yes" || answer == "Yes" || answer == "YES" || answer == "y" || answer == "Y";
                };

            return api::packCommand(cache, packDirectory, commands, std::cout, console);
        }
        auto request = chart::app::cli::parse(argc, argv);
        if (request.help) {
            std::cout << chart::app::cli::usage;
            return 0;
        }
        if (online && (request.configuration.network.offline || request.configuration.network.packsOnly))
            throw std::invalid_argument("Conflicting network modes");
        if (force && skip)
            throw std::invalid_argument("Choose --setup or --skip-setup");
        if (!weather.file.empty()) {
            auto viewer = request;
            viewer.snapshot.clear();
            viewer.frames = 0;
            if (!setup::interactive(viewer))
                throw std::invalid_argument("--grib cannot be combined with chart management commands");
            if (!request.snapshot.empty() && (weather.play || weather.info || weather.file == request.snapshot ||
                (std::filesystem::exists(request.snapshot) && std::filesystem::equivalent(weather.file, request.snapshot))))
                throw std::invalid_argument("Use a separate snapshot file without --grib-play or --grib-info");
            if (weather.info) {
                if (request.frames || !routePreview.empty() || force ||
                    weather.seen.size() > 2 + std::size_t(weather.field.has_value()))
                    throw std::invalid_argument("Use --grib-info with --grib FILE and optional --grib-field");
                weather.report();
                return 0;
            }
            skip = !force;
        }
        request.configuration.storage.packDirectory = std::move(packDirectory);
        auto &net = request.configuration.network;
        if (request.overlayDemo && !request.overlayBenchmark) {
            using Demo = chart::app::DemoPassage;
            auto& view = request.configuration.charts.view;
            if (!view)
                view = api::GeoBounds{Demo::area[0], Demo::area[1], Demo::area[2], Demo::area[3]};
            // The charts of this computer are enough unless the user asks for more.
            net.offline = !online && !net.packsOnly;
            skip = !force;
        }
        flags.network = online || net.offline || net.packsOnly || net.refresh;
        if (!routePreview.empty() && (request.snapshot.empty() || !request.configuration.network.offline ||
                                      request.overlayDemo || request.snapshot == routePreview ||
                                      (std::filesystem::exists(request.snapshot) &&
                                       std::filesystem::equivalent(request.snapshot, routePreview))))
            throw std::invalid_argument("Use --snapshot-route with --offline and a separate --snapshot PNG");
        if (!setup::interactive(request))
            return api::sdl::run(
                std::move(request),
                [routePreview, weather](auto plan) { chart::app::show(std::move(plan), nullptr, nullptr, routePreview, weather); },
                chart::app::showOverlayBenchmark);
        if (file.empty())
            file = setup::defaultFile();
        auto profile = setup::Profile::read(file);
        int step = force ? 0 : -1;
        if (!skip && !force) {
            if (!profile.complete())
                step = std::clamp(profile.data["setup"].value("step", 0), 0, 3);
            else {
                auto candidate = request;
                profile.apply(candidate, flags);
                if (!setup::ready(candidate.configuration))
                    step = 3;
            }
        }
        for (;;) {
            if (step >= 0 && !setup::wizard(profile, file, request, flags, step))
                return 0;
            auto job = request;
            if (profile.complete())
                profile.apply(job, flags);
            bool settings = false;
            auto code = api::sdl::run(
                std::move(job),
                [&](auto plan) {
                    settings = chart::app::show(std::move(plan), nullptr, &profile, {}, weather);
                },
                chart::app::showOverlayBenchmark);
            if (!settings || code)
                return code;
            step = profile.complete() ? 6 : 0;
        }
    } catch (const std::exception &error) {
        std::cerr << "chartplotter: " << error.what() << '\n';
        return 1;
    }
}
