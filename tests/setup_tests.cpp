#include <chart_api/chart/tools/profile.hpp>
#include <chart_api/chart/language.hpp>
#include <cmath>
#include <fstream>
#include <stdexcept>
using namespace chart::app::setup;
void require(bool ok) {
    if (!ok)
        throw std::runtime_error("Setup assertion failed");
}
int main() {
    auto root = fs::temp_directory_path() /
                ("chart_api-setup-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    auto file = root / "航海" / "config.json";
    auto p = Profile::read(file);
    require(!p.complete() && !p.vessel().draftMeters && !p.vessel().airDraftMeters && !p.vessel().antennaForwardMeters);
    require(!p.vessel().antennaElevationMeters);
    p.data["vessel"]["antennaElevationMeters"] = 0.;
    p.save(file);
    require(Profile::read(file).vessel().antennaElevationMeters == 0.);
    p.data["vessel"]["antennaElevationMeters"] = -0.25;
    p.save(file);
    require(Profile::read(file).vessel().antennaElevationMeters == -0.25);
    api::JobRequest request;
    require(interactive(request));
    request.prepareCached = true;
    require(!interactive(request));
    request.prepareCached = false;
    request.snapshot = "chart.png";
    require(!interactive(request));
    request.snapshot.clear();
    request.frames = 1;
    require(!interactive(request));
    request.frames = 0;
    request.overlayDemo = true; // Uses the language, units and packs of the profile.
    require(interactive(request));
    request.overlayBenchmark = true;
    require(!interactive(request));
    request.overlayDemo = request.overlayBenchmark = false;
    auto &v = p.data["vessel"];
    v = {{"lengthMeters", 12.},
         {"beamMeters", 3.8},
         {"draftMeters", 1.85},
         {"airDraftMeters", 17.5},
         {"antennaElevationMeters", 3.2},
         {"antennaForwardMeters", offset(3.5, false, 12)},
         {"antennaStarboardMeters", offset(1.25, true, 3.8)}};
    p.data["routing"] = {{"underKeelClearanceMeters", .5}, {"overheadClearanceMeters", 1.}};
    require(p.vessel().antennaForwardMeters == -2.5 && std::abs(*p.vessel().antennaStarboardMeters - .65) < 1e-6 &&
            !outside(p.vessel()));
    require(offset(2.5, false, {}) == -2.5 && offset(.65, false, {}) == -.65);
    v["antennaStarboardMeters"] = -2;
    require(outside(p.vessel()));
    v["antennaStarboardMeters"] = 0;
    require(p.vessel().antennaStarboardMeters == 0);
#ifdef CHART_API_CHART_QUERIES
    auto route = p.routing();
    require(*route.draftMeters + route.minimumUnderKeelClearanceMeters == 2.35);
    require(*route.airDraftMeters + route.minimumOverheadClearanceMeters == 18.5);
#endif
    p.data["setup"]["completed"] = true;
    p.data["storage"]["packDirectory"] = utf8(root / "charts");
    p.data["appearance"]["language"] = "de";
    p.data["units"]["depth"] = "ft";
    p.save(file);
    p = Profile::read(file);
    require(p.complete() && p.vessel().draftMeters == 1.85);
    require(p.vessel().antennaElevationMeters == 3.2 && p.vessel().airDraftMeters == 17.5);
    p.apply(request, {});
    require(request.configuration.network.packsOnly && !request.configuration.network.offline);
    require(chart::ui::language() == "de" && request.configuration.display.soundingUnits == api::Units::feet);
    require(directory(request.configuration) == root / "charts");
    chart::ui::selectLanguage("es");
    request.configuration.network = {.offline = true};
    request.configuration.storage.packDirectory = root / "other";
    request.configuration.display.soundingUnits = api::Units::fathoms;
    p.apply(request, {true, true, true, true});
    require(request.configuration.network.offline && !request.configuration.network.packsOnly);
    require(chart::ui::language() == "es" && directory(request.configuration) == root / "other" &&
            request.configuration.display.soundingUnits == api::Units::fathoms);
    p.data["startup"] = {{"longitude", 12.}, {"latitude", 55.}};
    api::JobRequest home;
    p.apply(home, {});
    require(home.configuration.charts.view.has_value());
    api::JobRequest selected;
    selected.configuration.charts.remoteCells = {"NL5TEST"};
    p.apply(selected, {});
    require(!selected.configuration.charts.view);
    auto tmp = file;
    tmp += ".tmp";
    std::ofstream(tmp) << "{";
    require(Profile::read(file).complete());
    fs::rename(file, tmp);
    auto recovered = Profile::read(file);
    require(recovered.complete());
    // Block staging and force a failed save while only .tmp exists.
    auto stage = file;
    stage += ".writing";
    fs::create_directory(stage);
    bool failed = false;
    try {
        recovered.save(file);
    } catch (const std::system_error &) {
        failed = true;
    }
    require(failed && Profile::read(file).complete());
    fs::remove(stage);
    recovered.save(file);
    require(fs::exists(file) && !fs::exists(tmp) && Profile::read(file).complete());
    // Terms stay accepted until their text changes.
    const std::string terms = "NOAA terms";
    auto open = Profile::read(file);
    require(!open.acceptedNoaa(terms) && !open.acceptedNoaa(""));
    open.data["vessel"]["name"] = "Unsaved";
    open.acceptNoaa(terms);
    require(open.acceptedNoaa(terms) && !open.acceptedNoaa(terms + ".") && !Profile::read(file).acceptedNoaa(terms));
    Profile::rememberNoaa(file, terms);
    const auto kept = Profile::read(file);
    require(kept.acceptedNoaa(terms) && !kept.acceptedNoaa(terms + ".") && kept.complete());
    require(kept.vessel().draftMeters == 1.85 && kept.data["vessel"].value("name", "") != "Unsaved");
    for (auto damaged : {R"({"agreements":7})", R"({"agreements":{"noaa":true}})", R"({"agreements":{"noaa":{"terms":1}}})"}) {
        std::ofstream(file) << damaged;
        require(!Profile::read(file).acceptedNoaa(terms));
        Profile::rememberNoaa(file, terms);
        require(Profile::read(file).acceptedNoaa(terms));
    }
    std::ofstream(file) << R"({"setup":{"completed":true}})";
    require(Profile::read(file).complete());
    for (auto invalid : {R"({"schemaVersion":999})", R"({"schemaVersion":1.5})", R"({"schemaVersion":"1"})",
                         R"({"network":{"mode":null}})"}) {
        std::ofstream(file) << invalid;
        bool rejected = false;
        try {
            Profile::read(file);
        } catch (const std::runtime_error &) {
            rejected = true;
        }
        require(rejected);
    }
    fs::remove_all(root);
}
