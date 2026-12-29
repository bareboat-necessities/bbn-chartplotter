#include "../src/app/setup/cart.hpp"
#include <limits>
#include <source_location>
#include <stdexcept>

using namespace chart::app::setup;
using Ids = std::set<std::string>;

static void check(bool ok, std::source_location where = std::source_location::current()) {
    if (!ok)
        throw std::runtime_error("Cart assertion failed on line " + std::to_string(where.line()));
}

static api::PackInfo product(std::string id, std::string type, std::string relief = {}) {
    api::PackInfo p;
    p.id = std::move(id);
    p.type = std::move(type);
    p.terrain = std::move(relief);
    p.revision = "2";
    p.compressedBytes = 20;
    p.installedBytes = 50;
    return p;
}

int main() {
    api::PackReport catalogue;
    auto &packs = catalogue.packs;
    packs = {product("world-shapes", "shapes", "world-3d"), product("world-3d", "terrain"),
             product("west", "vector", "shared"), product("islands", "vector", "shared"),
             product("shared", "terrain"), product("inland", "vector", "unpublished"),
             product("survey", "vector"), product("coast", "terrain")};
    packs[2].collection = "europe";
    packs[3].collection = "new-region";
    packs[3].name = "Islands and offshore waters";
    packs[3].remainingBytes = 3;
    check(transferBytes(packs[3]) == 3 && transferBytes(packs[2]) == 20);
    check(packRegion(packs[2]) == "Europe" && packRegion(packs[3]) == "New Region");
    check(packName(packs[3]) == packs[3].name && packName(packs[0]) == "World basemap");
    check(localPackLabel("world-shapes") == "World basemap" && localPackLabel("world-3d") == "World 3D relief");
    check(localPackLabel("osea-europe-north-sea-3d") == "Europe North Sea 3D");
    check(localPackLabel("noaa-east") == "NOAA East");
    Ids selected;
    check(Cart(catalogue, selected, false).ids == Ids{"world-shapes"});
    togglePack(selected, "world-shapes");
    togglePack(selected, "world-shapes");
    check(selected == Ids{"world-shapes"});
    togglePack(selected, "west");
    selected.insert("west");
    Cart plain(catalogue, selected, false);
    check(plain.pending == 2 && plain.downloadBytes == 40 && plain.installationBytes == 100);
    check(plain.automatic.empty());
    Cart withRelief(catalogue, selected, true);
    check(withRelief.automatic == Ids{"world-3d", "shared"});
    check(withRelief.pending == 4 && withRelief.downloadBytes == 80);
    togglePack(selected, "islands");
    Cart combined(catalogue, selected, true);
    check(combined.automatic == withRelief.automatic);
    check(combined.pending == 5 && combined.downloadBytes == 83 && combined.installationBytes == 250);
    check(combined.requestIds().size() == 5);
    check(selected == Ids{"world-shapes", "islands", "west"});
    togglePack(selected, "west");
    check(Cart(catalogue, selected, true).automatic.contains("shared"));
    togglePack(selected, "islands");
    check(!Cart(catalogue, selected, true).ids.contains("shared"));
    togglePack(selected, "west");
    togglePack(selected, "shared");
    togglePack(selected, "coast");
    check(Cart(catalogue, selected, true).automatic == Ids{"world-3d"});
    check(Cart(catalogue, selected, false).ids == selected);
    packs[0].installedRevision = "2";
    packs[1].installedRevision = "2";
    packs[4].installedRevision = "1";
    selected = {"west", "inland", "survey"};
    Cart update(catalogue, selected, true);
    check(update.pending == 4 && update.downloadBytes == 80 && update.installationBytes == 200);
    check(update.unavailable.empty() && !update.relief(packs[5]) && !update.relief(packs[6]));
    // Only installed packs have updates, whatever the cart holds.
    check(Updates(catalogue).ids == Ids{"shared"} && Updates(catalogue).downloadBytes == 20);
    packs[4].installedRevision = "2";
    check(Updates(catalogue).ids.empty());
    check(Cart(catalogue, selected, true).pending == 3);
    packs[4].installedExpired = true;
    check(Updates(catalogue).ids == Ids{"shared"});
    packs[4].offerExpired = true;
    check(Updates(catalogue).ids.empty());
    check(!Cart(catalogue, selected, true).ids.contains("shared"));
    packs[2].installedRevision = "2";
    check(transferBytes(packs[2]) == 0);
    packs[2].installedOnly = true;
    packs[5].offerExpired = true;
    selected.insert("removed");
    Cart stale(catalogue, selected, true);
    check(stale.unavailable == Ids{"inland", "removed"});
    check(stale.pending == 1 && stale.downloadBytes == 20);
    check(stale.requestIds() == std::vector<std::string>{"survey", "world-3d", "world-shapes"});
    packs[2].outdated = true;
    check(Cart(catalogue, selected, true).unavailable.contains("west"));
    check(Updates(catalogue).ids.empty());
    packs.clear();
    Cart empty(catalogue, {}, true);
    check(empty.unavailable == Ids{"world-shapes"});
    check(empty.requestIds() == std::vector<std::string>{"world-shapes"});
    packs.push_back(product("world-shapes", "shapes"));
    packs.push_back(product("coast", "virtual"));
    packs[1].compressedBytes = 0;
    check(Cart(catalogue, {"coast"}, true).estimated);
    catalogue.installationBytes = 47;
    catalogue.temporaryBytes = 21;
    catalogue.availableBytes = (16ULL << 20) + 68;
    check(!fitsStorage(catalogue));
    ++catalogue.availableBytes;
    check(fitsStorage(catalogue));
    catalogue.temporaryBytes = std::numeric_limits<std::uint64_t>::max();
    check(!fitsStorage(catalogue));
    catalogue.installationBytes = catalogue.temporaryBytes = catalogue.availableBytes = 0;
    check(fitsStorage(catalogue));
}
