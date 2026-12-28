#pragma once
#include <bbn/chart/packs.hpp>
#include <algorithm>
#include <map>

namespace chart::app::setup {
// Derive the display from the latest event per pack. Progress is a snapshot,
// not a sum of callbacks (attempts may restart after a range refusal).
struct BatchProgress {
    using Event = bbn::chart::PackInstallProgress;
    using Stage = bbn::chart::PackInstallStage;
    std::uint64_t received{}, total{};
    double rate{};
    unsigned installed{}, active{}, queued{};
    std::vector<Event> rows;

    static int priority(Stage stage) {
        switch (stage) {
        case Stage::failed:
            return 0;
        case Stage::extracting:
        case Stage::registering:
        case Stage::validating:
            return 1;
        case Stage::downloading:
            return 2;
        case Stage::verifyingDownload:
        case Stage::waitingForInstall:
            return 3;
        case Stage::installed:
            return 5;
        default:
            return 4;
        }
    }

    explicit BatchProgress(const std::map<std::string, Event> &events) {
        rows.reserve(events.size());
        for (auto &[id, e] : events) {
            rows.push_back(e);
            installed += e.stage == Stage::installed;
            queued += e.stage == Stage::queued || e.stage == Stage::checkingStorage ||
                      e.stage == Stage::resolvingDependencies;
            total += e.bytesToDownload;
            received += std::min(e.bytesDownloaded, e.bytesToDownload);
            if (e.stage == Stage::downloading) {
                active += e.activeTransfers;
                rate += e.bytesPerSecond;
            }
        }
        std::stable_sort(rows.begin(), rows.end(),
                         [](const Event &a, const Event &b) { return priority(a.stage) < priority(b.stage); });
    }
    std::optional<std::chrono::seconds> downloadTime() const {
        if (!active || rate < 1 || received >= total || !received)
            return {};
        auto seconds = (total - received) / rate;
        // A slow transfer may finish later than the pooled rate suggests.
        for (const auto &event : rows)
            if (event.stage == Stage::downloading && event.remaining)
                seconds = std::max(seconds, double(event.remaining->count()));
        if (seconds < 1 || seconds > 86400)
            return {};
        return std::chrono::seconds(static_cast<long long>(seconds));
    }
};
} // namespace chart::app::setup
