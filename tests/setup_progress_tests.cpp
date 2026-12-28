#include "../src/app/setup/progress.hpp"
#include <stdexcept>
#include <chart_api/chart/language.hpp>
#include <chart_api/chart/text_layout.hpp>
#include <string_view>

using chart::app::setup::BatchProgress;
using Stage = BatchProgress::Stage;
int main() {
    using namespace std::string_view_literals;
    for (auto code : {"es", "fr", "ru", "de", "pt", "it", "nl", "nb", "sv", "fi", "ja", "ko",
                      "pl", "uk", "tr", "ar", "el", "zh", "fa", "sr", "cs", "ro", "hu"}) {
        chart::ui::selectLanguage(code);
        for (auto stage : chart::app::setup::stageNames)
            if (chart::ui::tr(stage) == stage)
                throw std::runtime_error(std::string(code) + " missing " + stage);
        for (auto wait : {"Waiting for basemap", "Waiting for world 3D", "All downloads busy",
                          "Waiting for installer", "Starts automatically", "Waiting for data"})
            if (chart::ui::tr(wait) == wait)
                throw std::runtime_error(std::string(code) + " missing " + wait);
    }
    chart::ui::selectLanguage("ru");
    if (chart::widgets::foldCase(chart::ui::tr("Europe")) != "европа")
        throw std::runtime_error("Russian region search is case sensitive");
    if (chart::ui::tr("Ready to install") != "Готово к установке" ||
        chart::ui::tr("Your cart") != "Ваша корзина" || chart::ui::tr("Boat draft") != "Осадка")
        throw std::runtime_error("Missing Russian setup labels");
    chart::ui::selectLanguage("es");
    if (chart::ui::tr("Ready to install") != "Listo para instalar" || chart::ui::tr("Queued") != "En cola" ||
        chart::ui::tr("Boat draft") != "Calado")
        throw std::runtime_error("Missing Spanish progress labels");

    std::map<std::string, BatchProgress::Event> events;
    auto &a = events["a"];
    a.stage = Stage::installed;
    a.bytesToDownload = a.bytesDownloaded = 100;
    auto &b = events["b"];
    b.stage = Stage::downloading;
    b.bytesToDownload = 900;
    b.bytesDownloaded = 150;
    b.bytesPerSecond = 25;
    b.activeTransfers = 3;
    events["c"].stage = Stage::extracting;
    events["d"].stage = Stage::queued;
    BatchProgress batch(events);
    if (batch.received != 250 || batch.total != 1000 || batch.installed != 1 || batch.active != 3 ||
        batch.queued != 1 || batch.rows.front().stage != Stage::extracting ||
        batch.downloadTime() != std::chrono::seconds(30))
        throw std::runtime_error("Incorrect byte weighting or disk activity");
    b.remaining = std::chrono::seconds(45);
    if (BatchProgress(events).downloadTime() != b.remaining)
        throw std::runtime_error("Batch estimate shorter than an active download");
    b.stage = Stage::waitingForInstall;
    b.bytesDownloaded = 900;
    auto waiting = BatchProgress(events);
    if (waiting.downloadTime() || waiting.rate || waiting.active || waiting.installed != 1)
        throw std::runtime_error("Transfer completion is not installation");
    b.stage = Stage::failed;
    if (BatchProgress(events).rows.front().stage != Stage::failed || BatchProgress({}).downloadTime())
        throw std::runtime_error("Failure or empty batch");

    events.clear();
    auto &base = events["world-shapes"];
    base.packId = "world-shapes";
    base.stage = Stage::saving;
    base.bytesToExtract = base.bytesExtracted = 150;
    base.overallFraction = .99;
    auto &region = events["region"];
    region.packId = "region";
    region.stage = Stage::waitingForInstall;
    region.bytesDownloaded = region.bytesToDownload = 100;
    auto &relief = events["world-3d"];
    relief.packId = "world-3d";
    relief.stage = Stage::downloading;
    relief.activeTransfers = 4;
    auto &next = events["next"];
    next.packId = "next";
    next.bytesToDownload = 100;
    auto saving = BatchProgress(events);
    if (saving.rows.front().stage != Stage::saving || saving.fraction() != 397. / 500 ||
        saving.description(region) != "Waiting for basemap"sv || saving.description(next) != "All downloads busy"sv)
        throw std::runtime_error("Active disk operation hidden or incorrect wait reason");
    base.stage = Stage::installed;
    if (BatchProgress(events).description(region) != "Waiting for world 3D"sv)
        throw std::runtime_error("Waiting on a completed basemap");
    relief.stage = Stage::installed;
    next.stage = Stage::validating;
    next.bytesDownloaded = 100;
    auto finalizing = BatchProgress(events);
    if (finalizing.description(region) != "Waiting for installer"sv || finalizing.fraction() >= 1)
        throw std::runtime_error("Completed before activation");
    region.stage = next.stage = Stage::installed;
    if (BatchProgress(events).fraction() != 1 || BatchProgress({}).fraction() != 0)
        throw std::runtime_error("Incorrect completion state");

    events.clear();
    auto &saved = events["saved"];
    saved.stage = Stage::validating;
    saved.overallFraction = .37;
    if (BatchProgress(events).fraction() != .37)
        throw std::runtime_error("Verification of an unpacked revision lost its percentage");
    saved.savedRevisionBytes = 100;
    events["new"].bytesToExtract = 50;
    if (BatchProgress(events).fraction() != .185 || saved.bytesToExtract)
        throw std::runtime_error("Mixed batch ignored validation of a saved revision");
}
