/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "charts/loading/detail.hpp"

namespace chart {

CellCancellation::CellCancellation(const std::vector<std::string>& cells,
                                   std::shared_ptr<const ProviderCatalogue> catalogue)
    : catalogue_(std::move(catalogue)) {
    for (std::size_t index = 0; index < cells.size(); ++index) {
        cells_.try_emplace(cells[index], Cell{index, {}});
        if (const auto id = package(cells[index])) packages_.try_emplace(*id);
    }
}

std::optional<CellCancellation::Package> CellCancellation::package(const std::string& cell) const {
    // NOAA has one archive per cell, outside the regional catalogue. Back
    // the key with our own copy even if the caller passed temporary IDs.
    if (cell.size() == 8 && cell.starts_with("US")) {
        const auto stored = cells_.find(cell);
        if (stored != cells_.end()) return Package{ChartProvider::noaa, stored->first};
    }
    if (!catalogue_) return std::nullopt;
    const auto found = catalogue_->find(cell);
    if (found == catalogue_->end()) return std::nullopt;
    // The individual sheets share a single transfer across pans and zooms.
    if (found->second.snapshotOnly()) return Package{found->second.provider, brazilRasterSnapshotUrl};
    return Package{found->second.provider, found->second.archiveId()};
}

void CellCancellation::keepOnly(const std::vector<std::string>& keep) {
    const std::unordered_set<std::string_view> wanted(keep.begin(), keep.end());
    std::set<Package> wantedPackages;
    if (!packages_.empty()) {
        for (const auto& cell : keep) {
            if (const auto id = package(cell)) wantedPackages.insert(*id);
        }
    }
    // request_stop runs callbacks synchronously. No cancellation lock may be
    // held here because a callback can inspect cell or transfer state.
    for (auto& [cell, task] : cells_) {
        if (!wanted.contains(cell)) task.stop.request_stop();
    }
    for (auto& [id, transfer] : packages_) {
        if (!wantedPackages.contains(id)) transfer.stop.request_stop();
    }
}

bool CellCancellation::keepPredictedTransfer(std::span<const std::string> missing) {
    if (missing.empty() || !packageTransferring(missing.front())) return false;
    const auto shared = package(missing.front());
    // Never delay another missing chart, especially one already on disk.
    if (!std::ranges::all_of(missing, [&](const auto& id) { return package(id) == shared; })) return false;
    for (auto& [id, task] : cells_) task.stop.request_stop();
    for (auto& [id, transfer] : packages_) {
        if (id != *shared) transfer.stop.request_stop();
    }
    return true;
}

bool CellCancellation::cancelled(const std::string& cell) const {
    return token(cell).stop_requested();
}

std::stop_token CellCancellation::token(const std::string& cell) const {
    const auto found = cells_.find(cell);
    return found == cells_.end() ? std::stop_token{} : found->second.stop.get_token();
}

std::stop_token CellCancellation::transferToken(const std::string& cell) const {
    if (const auto id = package(cell)) {
        const auto found = packages_.find(*id);
        if (found != packages_.end()) return found->second.stop.get_token();
    }
    return token(cell);
}

bool CellCancellation::packageTransferring(const std::string& cell) const {
    const auto id = package(cell);
    if (!id) return false;
    const std::lock_guard lock(transferMutex_);
    const auto found = packages_.find(*id);
    return found != packages_.end() && found->second.active && !found->second.stop.stop_requested();
}

void CellCancellation::setPackageTransferring(const std::string& cell, bool active) {
    const auto id = package(cell);
    if (!id) return;
    const std::lock_guard lock(transferMutex_);
    const auto found = packages_.find(*id);
    if (found == packages_.end()) return;
    if (active) ++found->second.active;
    else if (found->second.active) --found->second.active;
}

std::size_t CellCancellation::rank(const std::string& cell) const {
    const auto found = cells_.find(cell);
    return found == cells_.end() ? std::numeric_limits<std::size_t>::max() : found->second.rank;
}

} // namespace chart
