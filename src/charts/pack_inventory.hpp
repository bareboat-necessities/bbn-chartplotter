// Copyright (c) 2026 Mikhail Grushinskiy
#pragma once

#include "cache/freshness.hpp"
#include "charts/inventory_store.hpp"
#include "charts/pack_roots.hpp"
#include "downloader/chart_provider.hpp"

#include <list>

namespace chart {

// Bound open inventory connections independently of the number installed.
// No feature database is opened to discover charts or draw the piano.
inline std::shared_ptr<InventoryStore> packInventory(const std::filesystem::path& root) {
    const std::scoped_lock lock(currentPacks()->mutex);
    auto& recent = currentPacks()->inventories;
    auto it = std::ranges::find(recent, root, &pack_roots_detail::InventoryEntry::first);
    if (it == recent.end()) {
        recent.emplace_front(root, std::make_shared<InventoryStore>(root / "chart-inventory.sqlite", true));
        if (recent.size() > 4) recent.pop_back();
    } else {
        recent.splice(recent.begin(), recent, it);
    }
    return recent.front().second;
}

// The writable inventory may outlive its generation files. Only let it
// take precedence over a mounted pack while the published files exist.
inline bool localGenerationAvailable(const std::filesystem::path& cache, const InventoryRevision& revision) {
    namespace fs = std::filesystem;
    const auto& relative = revision.generationManifest;
    if (relative.empty() || relative.is_absolute() || std::ranges::find(relative, fs::path("..")) != relative.end())
        return false;
    auto manifest = cache / relative;
    std::error_code error;
    if (!fs::is_regular_file(manifest, error)) return false;
    return isRasterProvider(revision.cell.provider) || fs::is_regular_file(manifest.replace_extension(".mesh"), error);
}

struct PackedChart {
    std::filesystem::path root;
    InventoryRevision revision;
};

inline std::optional<PackedChart> packedChart(std::string_view id, std::string_view version = {}) {
    const bool community = id.starts_with("openseamap:");
    const auto prefix = community ? "osea-" : id.starts_with("brasil:") ? "brazil-raster" :
        id.starts_with("peru:") ? "peru-raster" : id.find(':') == id.npos ? "noaa-" : "";
    if (!*prefix) return {};
    for (const auto& root : chartPackRoots()) {
        if (!root.parent_path().filename().string().starts_with(prefix)) continue;
        auto revision = packInventory(root)->active("installed", id, false);
        if (!revision || revision->generationManifest.empty() ||
            revision->status != InventoryStatus::prepared ||
            (!version.empty() && revision->providerFingerprint != version)) continue;
        return PackedChart{root, std::move(*revision)};
    }
    return {};
}

// NOAA has no provider fingerprint to compare. Consult the ordinary writable
// refresh record before allowing a pack to satisfy an online request.
inline bool reusePackedChart(std::string_view id, std::string_view version,
                             const std::filesystem::path& archive, RefreshPolicy policy, RefreshTime now) {
    if (!packedChart(id,version)) return false;
    if (id.find(':') != id.npos || (policy.maxAge.count()==0 && policy.manualSince==RefreshTime{}))
        return true;
    return !readRefreshStatus(archive).due(policy,now);
}

} // namespace chart
