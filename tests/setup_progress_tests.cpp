#include "../src/app/setup/progress.hpp"
#include <stdexcept>

using chart::app::setup::BatchProgress;
using Stage = BatchProgress::Stage;
int main() {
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
}
