// Copyright (c) 2026 Mikhail Grushinskiy
#pragma once

#include "sqlite/sqlite.hpp"
#include "charts/pack_context.hpp"

#include <algorithm>
#include <atomic>
#include <filesystem>
#include <map>
#include <list>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace chart {

class InventoryStore;

// Version of the pack manifests, release tags and catalogue of bbn-charts-packs.
// Packs of any other version are neither installed nor drawn.
inline constexpr int packVersion = 5;

// One snapshot per activation. Readers never walk staging directories or
// resolve stored absolute paths. A registry moved with its parent still works.
inline void setPackRoot(const std::filesystem::path& directory) {
    namespace fs = std::filesystem;
    std::vector<fs::path> next;
    pack_roots_detail::Extents extents;
    pack_roots_detail::Regions regions;
    if (!directory.empty() && fs::is_regular_file(directory / "registry.sqlite")) {
        const auto base = fs::canonical(directory);
        const auto name = (base / "registry.sqlite").u8string();
        auto registry = sqlite::open(reinterpret_cast<const char*>(name.c_str()), SQLITE_OPEN_READONLY);
        sqlite3_busy_timeout(registry.get(), 3000);
        // The pack manager creates this table last. A file without it has no packs yet.
        if (sqlite::Statement(registry.get(), "SELECT 1 FROM sqlite_master WHERE name='extent'").row()) {
            sqlite::Statement rows(registry.get(),
                "SELECT a.id,a.revision,e.w,e.e,e.s,e.north,json_extract(a.manifest,'$.coverage') FROM active a "
                "LEFT JOIN footprints f ON a.id=f.id LEFT JOIN extent e ON f.n=e.n "
                "WHERE json_extract(a.manifest,'$.version')=? ORDER BY a.revision DESC,a.id");
            rows.bind(1, packVersion);
            const auto safe = [](const std::string& value) {
                return !value.empty() && value != "." && value != ".." && value.size() <= 160 &&
                    value.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._-") ==
                        std::string::npos;
            };
            while (rows.row()) {
                const auto id = rows.text(0), revision = rows.text(1);
                if (!safe(id) || !safe(revision)) throw std::runtime_error("Invalid chart pack registry path");
                const auto root = base / id / revision;
                std::error_code error;
                if (next.empty() || next.back() != root) {
                    if (!fs::is_directory(root, error) || fs::canonical(root, error) != root) continue;
                    next.push_back(root);
                    if (id.starts_with("osea-") && !id.ends_with("-3d") && !rows.null(6))
                        regions.emplace(root, std::make_shared<const std::string>(rows.text(6)));
                }
                if (!rows.null(2)) extents[root].push_back({rows.real(2),rows.real(3),rows.real(4),rows.real(5)});
            }
        }
    }
    std::scoped_lock lock(currentPacks()->mutex);
    currentPacks()->regions.swap(regions);
    currentPacks()->roots.swap(next);
    currentPacks()->extents.swap(extents);
    currentPacks()->inventories.clear();
    // Unique among all registries, because workers cache what they read by it.
    static std::atomic<std::size_t> generations{};
    currentPacks()->generation = ++generations;
}

inline std::size_t packGeneration() {
    std::scoped_lock lock(currentPacks()->mutex);
    return currentPacks()->generation;
}

inline std::shared_ptr<const std::string> packRegionMask(const std::filesystem::path& root) {
    std::scoped_lock lock(currentPacks()->mutex);
    const auto it = currentPacks()->regions.find(root);
    return it == currentPacks()->regions.end() ? nullptr : it->second;
}

inline bool packIntersects(const std::filesystem::path& root, double west, double south,
                           double east, double north) {
    if (east < west) east += 360;
    std::scoped_lock lock(currentPacks()->mutex);
    const auto entry = currentPacks()->extents.find(root);
    if (entry == currentPacks()->extents.end()) return true;
    for (const auto& box : entry->second) {
        if (box.south > north || box.north < south) continue;
        for (int shift : {-360, 0, 360}) if (box.west + shift <= east && box.east + shift >= west) return true;
    }
    return false;
}

inline std::vector<std::filesystem::path> packRoots() {
    std::scoped_lock lock(currentPacks()->mutex);
    return currentPacks()->roots;
}

// The packs with a features.sqlite. Only these can answer what is charted.
inline std::vector<std::filesystem::path> vectorPackRoots(std::string_view prefix = {}) {
    auto roots = packRoots();
    std::erase_if(roots, [&](const auto& root) {
        const auto id = root.parent_path().filename().string();
        return !id.starts_with(prefix) || id.ends_with("-3d") ||
            (!id.starts_with("osea-") && !id.starts_with("noaa-"));
    });
    return roots;
}

// Every pack that draws charts, including the scanned sheets of Brazil and
// Peru. Those have an inventory but no features.sqlite.
inline std::vector<std::filesystem::path> chartPackRoots() {
    auto roots = packRoots();
    std::erase_if(roots, [](const auto& root) {
        const auto id = root.parent_path().filename().string();
        return id.ends_with("-3d") || id == "world-shapes" || id == "tides-currents";
    });
    return roots;
}

// A place worth opening first. The approach or harbour chart with the most
// data is usually the main port of the region.
inline std::optional<pack_roots_detail::Box> packHome(const std::filesystem::path& root) {
    const auto file = (root / "chart-inventory.sqlite").u8string();
    const auto db = sqlite::open(reinterpret_cast<const char*>(file.c_str()), SQLITE_OPEN_READONLY);
    sqlite::Statement row(db.get(),
        "SELECT p.west,p.east,p.south,p.north FROM head h JOIN revision r ON h.active=r.id "
        "JOIN part p ON p.revision=r.id WHERE h.collection='installed' AND r.generation_manifest<>'' "
        "AND p.excluded=0 AND p.east>p.west AND p.north>p.south AND p.south>-85 AND p.north<85 "
        "AND p.east-p.west<=2 AND p.north-p.south<=2 "
        "ORDER BY r.band IN (4,5) DESC,r.source_bytes DESC,r.band,h.identity LIMIT 1");
    if (!row.row()) return {};
    return pack_roots_detail::Box{row.real(0),row.real(1),row.real(2),row.real(3)};
}

inline bool hasNoaaPacks() { return !vectorPackRoots("noaa-").empty(); }

} // namespace chart
