// Copyright (c) 2026 Mikhail Grushinskiy
#pragma once

#include "charts/inventory_store.hpp"
#include "charts/pack_roots.hpp"

#include <list>

namespace chart {

// Bound open inventory connections independently of the number installed.
// No feature database is opened to discover charts or draw the piano.
inline std::shared_ptr<InventoryStore> packInventory(const std::filesystem::path& root) {
    using Entry = std::pair<std::filesystem::path, std::shared_ptr<InventoryStore>>;
    static std::mutex mutex;
    static std::list<Entry> recent;
    const std::scoped_lock lock(mutex);
    auto it = std::ranges::find(recent, root, &Entry::first);
    if (it == recent.end()) {
        recent.emplace_front(root, std::make_shared<InventoryStore>(root / "chart-inventory.sqlite", true));
        if (recent.size() > 4) recent.pop_back();
    } else {
        recent.splice(recent.begin(), recent, it);
    }
    return recent.front().second;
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

} // namespace chart
