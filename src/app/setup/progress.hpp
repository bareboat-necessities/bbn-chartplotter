#pragma once
#include <chart_api/chart/packs.hpp>
#include <algorithm>
#include <map>

namespace chart::app::setup {
// Both setup and the pack manager consume the same public stage events.
inline constexpr const char *stageNames[] = {
    "Queued", "Preparing charts", "Checking storage", "Downloading", "Verifying", "Unpacking",
    "Validating", "Installing", "Installed", "Paused", "Cancelled", "Failed", "Ready to install",
    "Checking saved files", "Preparing chart symbols", "Saving to disk", "Retrying download"};
static_assert(std::size(stageNames) == int(chart_api::chart::PackInstallStage::retrying) + 1);

// Derive the display from the latest event per pack. Progress is a snapshot,
// not a sum of callbacks (attempts may restart after a range refusal).
struct BatchProgress {
    using Event = chart_api::chart::PackInstallProgress;
    using Stage = chart_api::chart::PackInstallStage;
    std::uint64_t received{}, total{};
    double rate{};
    unsigned installed{}, active{}, queued{};
    double completedWork{}, totalWork{};
    std::vector<Event> rows;
    bool needsBase{}, needsRelief{};

    static bool installing(Stage stage) {
        return stage == Stage::saving || stage == Stage::preparingSymbols || stage == Stage::extracting ||
               stage == Stage::registering || stage == Stage::validating;
    }

    static int priority(Stage stage) {
        if (installing(stage))
            return 1;
        switch (stage) {
        case Stage::downloading:
        case Stage::checkingSaved:
        case Stage::verifyingDownload:
        case Stage::retrying:
            return 2;
        case Stage::failed:
            return 0;
        case Stage::waitingForInstall:
            return 4;
        case Stage::installed:
            return 6;
        default:
            return 5;
        }
    }

    explicit BatchProgress(const std::map<std::string, Event> &events) {
        rows.reserve(events.size());
        for (auto &[id, e] : events) {
            rows.push_back(e);
            if (e.stage != Stage::installed && e.stage != Stage::failed && e.stage != Stage::cancelled) {
                needsBase |= id == "world-shapes";
                needsRelief |= id == "world-3d";
            }
            installed += e.stage == Stage::installed;
            queued += e.stage == Stage::queued || e.stage == Stage::checkingStorage ||
                      e.stage == Stage::resolvingDependencies;
            totalWork += e.workBytes();
            if (e.stage == Stage::installed)
                completedWork += e.workBytes();
            else if (e.overallFraction)
                completedWork += *e.overallFraction * e.workBytes();
            else
                completedWork += e.bytesDownloaded + e.bytesExtracted;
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
    // Keep failures visible in the list without hiding the current operation.
    const Event *current() const {
        auto it = std::ranges::find_if(rows, [](const auto &e) {
            return e.stage != Stage::failed && e.stage != Stage::cancelled;
        });
        return it == rows.end() ? nullptr : &*it;
    }

    std::string_view description(const Event &e) const {
        if (e.stage == Stage::queued || e.stage == Stage::waitingForInstall) {
            if (e.stage == Stage::queued && e.bytesToDownload && active >= 4)
                return "All downloads busy";
            if (needsBase && e.packId != "world-shapes")
                return "Waiting for basemap";
            if (needsRelief && e.packId != "world-shapes" && e.packId != "world-3d")
                return "Waiting for world 3D";
            if (auto work = current(); work && installing(work->stage))
                return "Waiting for installer";
            return e.stage == Stage::queued ? "Starts automatically" : "Downloaded";
        }
        return stageNames[int(e.stage)];
    }

    // Use the installer’s measured fraction. Saving and activation still have
    // to succeed before the indicator can reach 100%.
    double fraction() const {
        if (rows.empty()) return 0;
        if (installed == rows.size()) return 1;
        if (totalWork) return std::min(.99, completedWork / totalWork);
        // A complete revision left by an interrupted activation has no
        // download or extraction budget. Its verification still reports work.
        double done = 0;
        for (const auto &row : rows)
            done += row.stage == Stage::installed ? 1. : row.overallFraction.value_or(0.);
        return std::min(.99, done / rows.size());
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
