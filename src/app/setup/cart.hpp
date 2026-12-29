#pragma once
#include <chart_api/chart/packs.hpp>
#include <chart_api/chart/language.hpp>
#include <cctype>
#include <map>
#include <set>

namespace chart::app::setup {
namespace api = chart_api::chart;

inline bool packCurrent(const api::PackInfo &pack) {
    return !pack.outdated && !pack.installedExpired && !pack.installedRevision.empty() &&
           pack.installedRevision == pack.revision;
}

inline bool packAvailable(const api::PackInfo &pack) {
    return !pack.installedOnly && !pack.offerExpired;
}

// The publisher offers another revision of an installed pack.
inline bool packUpdate(const api::PackInfo &pack) {
    return !pack.installedRevision.empty() && !packCurrent(pack) && packAvailable(pack);
}

inline std::uint64_t transferBytes(const api::PackInfo &pack) {
    return packCurrent(pack) ? 0 : pack.remainingBytes.value_or(pack.compressedBytes);
}

inline std::string collectionLabel(std::string token) {
    bool first = true;
    for (auto &c : token) {
        if (c == '-' || c == '_')
            c = ' ';
        if (first)
            c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
        first = c == ' ';
    }
    return token;
}

inline std::string packRegionKey(const api::PackInfo &pack) {
    if (pack.collection == "hydro" || pack.collection == "world" || pack.type == "shapes")
        return "World";
    if (pack.collection == "noaa")
        return "North America";
    if (pack.collection == "brazil" || pack.collection == "peru")
        return "South America";
    if (!pack.collection.empty())
        return collectionLabel(pack.collection);
    return pack.region.empty() ? "Other" : collectionLabel(pack.region);
}

inline std::string packRegion(const api::PackInfo &pack) {
    const auto key = packRegionKey(pack);
    return ui::packLabel(key, key);
}

inline std::string packProduct(const api::PackInfo &pack) {
    if (pack.type == "terrain")
        return "3D relief";
    if (pack.type == "virtual")
        return "Raster charts";
    if (pack.type == "vector") {
        if (pack.provider == "noaa" || pack.collection == "noaa")
            return "NOAA ENC";
        return pack.provider == "osea" ? "OpenSeaMap" : "Vector charts";
    }
    if (pack.type == "hydro")
        return "Tide stations";
    if (pack.type == "shapes")
        return "Coastlines";
    return collectionLabel(pack.type);
}

inline std::string packName(const api::PackInfo &pack) {
    if (pack.id == "world-shapes")
        return ui::packLabel(pack.id, "World basemap");
    return ui::packLabel(pack.id, pack.name.empty() || pack.name == pack.id ? collectionLabel(pack.id) : pack.name);
}

// Label local choices without opening every pack on the UI thread. The
// manager supplies the publisher's full chart title during review.
inline std::string localPackLabel(std::string id) {
    if (id == "world-shapes" || id == "world-3d")
        return id == "world-shapes" ? "World basemap" : "World 3D relief";
    if (id == "tides-currents")
        return "Tides and currents";
    if (id.starts_with("osea-"))
        id.erase(0, 5);
    if (id.starts_with("noaa-"))
        id.replace(0, 4, "NOAA");
    if (id.ends_with("-3d"))
        id.back() = 'D';
    return collectionLabel(id);
}

inline bool fitsStorage(const api::PackReport &report) { return report.fitsStorage(); }

inline void togglePack(std::set<std::string> &selected, const std::string &id) {
    if (id == "world-shapes" || !selected.erase(id))
        selected.insert(id);
}

// A projection of a single catalogue snapshot and the user's saved choices.
// Only explicit choices are persisted. Recompute the projection when a chart,
// the relief preference, the storage location or the catalogue changes.
class Cart {
    std::map<std::string, const api::PackInfo *> byId;

  public:
    std::set<std::string> ids, automatic, unavailable;
    std::uint64_t downloadBytes{}, installationBytes{};
    std::size_t pending{};
    bool estimated{};

    Cart(const api::PackReport &catalogue, const std::set<std::string> &selected, bool autoRelief) : ids(selected) {
        for (const auto &pack : catalogue.packs)
            byId.emplace(pack.id, &pack);
        ids.insert("world-shapes");
        if (autoRelief) {
            // V2 publishers supply the optional terrain relationship, including
            // worldwide relief. Unpublished counterparts never block charts.
            for (const auto &id : ids) {
                auto pack = find(id);
                if (!pack || (!packAvailable(*pack) && !packCurrent(*pack)))
                    continue;
                if (auto child = relief(*pack); child && !ids.contains(child->id))
                    automatic.insert(child->id);
            }
            ids.insert(automatic.begin(), automatic.end());
        }
        for (const auto &id : ids) {
            auto pack = find(id);
            if (pack && packCurrent(*pack))
                continue;
            if (!pack || !packAvailable(*pack)) {
                unavailable.insert(id);
                continue;
            }
            ++pending;
            estimated |= pack->type == "virtual" || !pack->installedBytes ||
                         (!pack->remainingBytes && !pack->compressedBytes);
            downloadBytes += transferBytes(*pack);
            installationBytes += pack->installedBytes;
        }
    }

    const api::PackInfo *find(const std::string &id) const {
        auto it = byId.find(id);
        return it == byId.end() ? nullptr : it->second;
    }

    const api::PackInfo *relief(const api::PackInfo &pack) const {
        auto child = find(pack.terrain);
        return child && child->type == "terrain" && (packAvailable(*child) || packCurrent(*child)) ? child : nullptr;
    }

    std::vector<std::string> requestIds() const {
        std::vector<std::string> result;
        for (const auto &id : ids) {
            auto pack = find(id);
            // Never silently drop a missing basemap. The manager must resolve
            // it or report an error. Installed-only revisions verify locally.
            if ((pack && packAvailable(*pack)) || (id == "world-shapes" && unavailable.contains(id)))
                result.push_back(id);
        }
        return result;
    }
};

// Everything on this device that a published catalogue can bring up to date.
struct Updates {
    std::set<std::string> ids;
    std::uint64_t downloadBytes{};
    bool estimated{};

    Updates() = default;
    explicit Updates(const api::PackReport &catalogue) {
        for (const auto &pack : catalogue.packs) {
            if (!packUpdate(pack))
                continue;
            ids.insert(pack.id);
            downloadBytes += transferBytes(pack);
            estimated |= pack.type == "virtual";
        }
    }
};
} // namespace chart::app::setup
