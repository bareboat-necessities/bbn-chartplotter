// The reference pack is transferred as an artifact. This binary deliberately
// has no feature writer, mesh compiler, or downloader for source charts.
#include "charts/cache.hpp"
#include "charts/pack_roots.hpp"
#include "packs/manager.hpp"
#include "platform/files.hpp"

#include <iostream>
#include <set>
#include <stdexcept>

namespace fs = std::filesystem;

void expect(bool ok, const char* reason) {
    if (!ok) throw std::runtime_error(reason);
}

sqlite::Connection db(const fs::path& path) {
    return sqlite::open(chart::platform::utf8(path).c_str(), SQLITE_OPEN_READONLY);
}

int count(sqlite3* file, const char* sql) {
    sqlite::Statement s(file, sql);
    expect(s.row(), "Missing scalar");
    return static_cast<int>(s.integer(0));
}

void inspect(const fs::path& directory) {
    chart::setPackRoot(directory);
    const auto roots = chart::vectorPackRoots("noaa-");
    expect(roots.size() == 1, "Missing active vector pack");
    const auto& pack = roots.front();
    const auto inventory = db(pack / "chart-inventory.sqlite");
    const auto routing = db(pack / "features.sqlite");
    expect(count(routing.get(), "SELECT count FROM feature_layout") == 4, "Wrong feature layout");
    std::set<std::string> cells;
    sqlite::Statement heads(inventory.get(),
        "SELECT h.identity, r.generation_manifest FROM head h JOIN revision r ON r.id=h.active "
        "WHERE h.collection='installed'");
    while (heads.row()) {
        auto page = pack / heads.text(1);
        expect(fs::is_regular_file(page), "Missing installed generation");
        page.replace_extension(".mesh");
        const auto mesh = chart::readCache(page, nullptr, {}, {.verifyFrames=true});
        expect(mesh.name == heads.text(0) && !mesh.tiles.empty(), "Wrong or empty vector mesh");
        expect(cells.insert(mesh.name).second, "Duplicate installed generation");
    }
    expect(cells.size() == 127, "Lost input charts");
    for (int i = 0; i < 4; ++i) {
        auto shard = db(pack / ("features.sqlite.part-" + std::to_string(i) + ".sqlite"));
        expect(count(shard.get(), "SELECT count(*) FROM generation_inventory_path "
                                  "WHERE path='chart-inventory.sqlite'") == 1, "Nonportable inventory binding");
        sqlite::Statement rows(shard.get(),
            "SELECT DISTINCT d.cell FROM dataset d JOIN dataset_record f ON f.dataset_id=d.id "
            "JOIN feature_extent e ON f.id=e.id WHERE e.west<=-72 AND e.east>=-72 "
            "AND e.south<=40.5 AND e.north>=40.5");
        while (rows.row()) {
            sqlite::Statement route(routing.get(), "SELECT shard FROM feature_route WHERE cell=?");
            route.bind(1, rows.text(0));
            expect(route.row() && route.integer(0)==i, "Incorrect feature routing");
            expect(cells.erase(rows.text(0)) == 1, "Duplicate or unknown spatial result");
        }
    }
    expect(cells.empty(), "Geographic query missed an indexed buoy");
    std::cout << "Read 127 vector meshes and queried four shards at 72 W, 40.5 N\n";
}

int main() try {
    auto run = [](const fs::path& root, const std::vector<std::string>& args) {
        bbn::packs::configure(root, nullptr);
        expect(bbn::packs::run(args, std::cout) == 0, "Pack management operation failed");
    };
    const fs::path initial = "installed";
    const fs::path moved = u8"移動 charts";
    run(initial, {"--offline", "--install-pack-dir", "reference"});
    inspect(initial);
    run(initial, {"--offline", "--verify-packs"});
    fs::rename(initial, moved);
    inspect(moved);
    run(moved, {"--offline", "--verify-pack", "noaa-east"});
    return 0;
} catch (const std::exception& failure) {
    std::cerr << failure.what() << '\n';
    return 1;
}
