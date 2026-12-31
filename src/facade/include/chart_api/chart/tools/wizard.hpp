#pragma once
#include <chart_api/chart/tools/profile.hpp>
#include <chart_api/chart/tools/pack_controls.hpp>

namespace chart::app::setup {
// Keep the saved chart checkpoint stable. Hosts may insert pages 1 and 2.
enum Page { startPage, firstHostPage, secondHostPage, chartsPage, installPage, readyPage, settingsPage };

struct WizardForm : PackControls {
    struct Sides {
        std::string first, second;
        bool chosen{};
    };
    struct Choice {
        std::string name, icon{}, note{};
    };
    Profile &profile;
    Json &j;
    int step;
    bool single{}, second{};
    std::string message;
    widgets::Click followUp;
    WizardForm(Profile &p, int start) : profile(p), j(p.data), step(start) {}
    virtual ~WizardForm() = default;
    virtual void checkpoint() = 0;
    virtual void go(int) = 0;
    virtual void next() = 0;
    virtual void back() = 0;
    virtual void head(const std::string &, widgets::Click, bool close = false) = 0;
    virtual void notices(bool failures = true) = 0;
    virtual void open(std::string, widgets::Click, bool document = false) = 0;
    virtual void edit(std::string, std::string, bool, std::function<void(std::string)>,
                      std::optional<Sides> = {}) = 0;
    virtual void choose(std::string, std::vector<Choice>, std::function<void(std::string)>,
                        std::string current = {}, int across = 1) = 0;
    virtual bool unchanged() const = 0;
    std::string unit() const { return j.at("units").at("dimensions").get<std::string>(); }
};

struct Tile {
    std::string icon;
    unsigned hue;
    std::string name, value;
    widgets::Click click;
};

// One instance for the lifetime of the wizard. The engine owns the page
// history, keypad, chart jobs, verification, profile checkpoint and save.
struct WizardPages {
    virtual ~WizardPages() = default;
    virtual const char *name(int page) const = 0;
    virtual std::string icon(int page) const = 0;
    virtual void resetNavigation() = 0;
    virtual void tiles(std::vector<Tile> &, bool settings) = 0;
    virtual void draw() = 0;
    virtual void next() = 0;
    virtual void back() = 0;
    virtual bool validate(widgets::Click retry) = 0;
    virtual bool beginDrag(Point) = 0;
    virtual void move(Point) = 0;
};
using PageFactory = std::function<std::unique_ptr<WizardPages>(WizardForm &)>;
std::string trimmed(double value, int digits);
double parse(std::string, double min = 0, double max = 1e6);
bool wizard(Profile &, const fs::path &, const api::JobRequest &, Overrides, int step, PageFactory = {});
bool ready(api::EngineOptions);
// -1 opens the chart. Other results are persisted page identifiers.
int initialStep(const Profile &, const api::JobRequest &, Overrides, bool force, bool skip);
} // namespace chart::app::setup
