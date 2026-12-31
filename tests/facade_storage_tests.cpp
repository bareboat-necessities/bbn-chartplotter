#include "pack_fixture.hpp"
#include <chart_api/chart/chartplotter.hpp>
#include <chart_api/chart/durable_file.hpp>
#include <cstdlib>
#include <future>
#include <iostream>
namespace api = chart_api::chart;
using namespace std::chrono_literals;
template <class T> auto finish(api::Engine& engine, T task) {
    auto end = std::chrono::steady_clock::now() + 15s;
    for (;;) {
        engine.processEvents();
        auto r = task.result();
        if (r)
            return r.value();
        if (r.error().code != api::ErrorCode::invalidState)
            throw std::runtime_error(r.error().message);
        expect(std::chrono::steady_clock::now() < end, "Storage timeout");
        std::this_thread::sleep_for(2ms);
    }
}
int main() {
    auto pattern = (fs::temp_directory_path() / "chart_api-storage-XXXXXX").string();
    expect(chart::platform::mkdtemp(pattern.data()), "Temporary storage");
    fs::path root(pattern);
    {
        const auto previous = fs::current_path();
        fs::current_path(root);
        chart::saveDurableFile("state.json", "{}");
        expect(fs::file_size("state.json") == 2, "Save state in the current directory");
        chart::removeDurableFile("state.json");
        expect(!fs::exists("state.json"), "Remove state in the current directory");
        fs::current_path(previous);
    }
    {
        api::EngineOptions settings;
        settings.storage.cacheDirectory = root / "cache";
        settings.storage.packDirectory = root / "media-registry";
        settings.network.offline = true;
        auto engine = api::Engine::create(settings).value();
        engine->start().value();
        auto& storage = engine->storage();
        int installed{}, removed{}, verified{};
        auto a = engine->events().subscribe<api::PackInstalled>([&](auto& e) { installed += e.id == pack; });
        auto b = engine->events().subscribe<api::PackRemoved>([&](auto& e) { removed += e.id == pack; });
        auto c = engine->events().subscribe<api::PackVerificationCompleted>([&](auto&) { ++verified; });
        auto status = finish(*engine, storage.cacheStatus().value());
        expect(status->availableBytes > 0, "No available space");
        auto original = finish(*engine, storage.installedPacks().value());
        expect(original->packs.empty(), "Fresh registry");
        auto offline = storage.availablePacks().value();
        finish(*engine, storage.cacheStatus().value());
        expect(!offline.result() && offline.result().error().code == api::ErrorCode::offline,
               "Network in offline mode");
        Pack packFile("r1", {{"hydro/hydro.sqlite", database(root / "sample.sqlite")}, {"source", noise(1200000, 1)}});
        api::PackRequest usb{.action = api::PackAction::installMedia, .media = {packFile.save(root / "usb")}};
        std::vector<api::PackInstallProgress> events;
        usb.onProgress = [&](const auto& event) { events.push_back(event); };
        std::promise<void> gate;
        auto wait = gate.get_future();
        auto hold = engine
                        ->submit([&](auto, const auto&) -> api::Result<void> {
                            wait.wait();
                            return {};
                        })
                        .value();
        auto task = storage.packs(usb).value();
        task.operation.pause().value();
        gate.set_value();
        expect(task.operation.state() == api::OperationState::paused, "Transfer should be paused");
        auto begin = std::chrono::steady_clock::now();
        task.operation.resume().value();
        auto report = finish(*engine, task);
        expect(report->activated.size() == 1 && report->activated.front() == pack, "Media installation");
        expect(!events.empty() && events.back().stage == api::PackInstallStage::installed &&
               events.back().overallFraction == 1 && events.back().packId == pack &&
               events.back().bytesExtracted > 0 && events.back().bytesExtracted == events.back().bytesToExtract &&
               events.back().bytesDownloaded == 0, "Structured USB progress");
        if (std::getenv("CHART_API_FACADE_TIMING"))
            std::cout << "media_install_ms="
                      << std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - begin).count()
                      << '\n';
        auto otherSettings = settings;
        otherSettings.storage.packDirectory = root / "separate";
        auto other = api::Engine::create(otherSettings).value();
        other->start().value();
        expect(finish(*other, other->storage().installedPacks().value())->packs.empty(), "Pack registry leaked");
        auto info = finish(*engine, storage.packInfo(std::string(pack)).value());
        expect(info->packs.size() == 1 && info->packs.front().installedRevision == "r1", "Revision");
        auto product = info->packs.front();
        expect(api::packCurrent(product) && !api::packUpdate(product), "Current revision");
        product.revision = "r2";
        product.remainingBytes = 123;
        expect(api::packUpdate(product) && api::transferBytes(product) == 123, "Partial update");
        product.offerExpired = true;
        expect(!api::packAvailable(product) && !api::packUpdate(product), "Expired offer");
        auto updates = storage.updatePacks().value();
        expect(updates.operation.wait().error().code == api::ErrorCode::offline, "Update ignored offline mode");
        events.clear();
        api::PackRequest verify;
        verify.action = api::PackAction::verify;
        verify.ids = {std::string(pack)};
        verify.onProgress = usb.onProgress;
        auto checked = finish(*engine, storage.packs(verify).value());
        expect(checked->verified.size() == 1 && !events.empty() &&
               events.back().stage == api::PackInstallStage::validating &&
               events.back().overallFraction == 1 && !events.back().bytesDownloaded &&
               !events.back().bytesExtracted, "Verification progress");
        auto all = finish(*engine, storage.verifyPacks().value());
        expect(all->verified == checked->verified, "All installed packs must be verified");
        finish(*engine, storage.prunePacks().value());
        expect(finish(*engine, storage.installedPacks().value())->packs.size() == 1, "Pruned active pack");
        finish(*engine, storage.removePack(std::string(pack)).value());
        expect(finish(*engine, storage.installedPacks().value())->packs.empty(), "Removal");
        engine->processEvents();
        expect(installed == 1 && removed == 1 && verified == 2, "Storage notifications");
        finish(*engine, storage.pruneCache().value());
        expect(!api::exportPdf(*engine, {}), "Missing PDF output");
        auto output = root / "furniture.pdf";
        auto pdf = api::exportPdf(*engine, {.output = output, .layout = api::PdfLayout::furnitureReference}).value();
        finish(*engine, storage.cacheStatus().value());
        expect(pdf.result() && fs::file_size(output) > 1000, "Offline vector PDF");
        engine->shutdown();
        expect(!storage.installedPacks(), "Submission after shutdown");
    }
    fs::remove_all(root);
}
