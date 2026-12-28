// The reference pack is transferred as an artifact. This binary deliberately
// has no feature writer, mesh compiler, or downloader for source charts.
#include "charts/cache.hpp"
#include "terrain/pack_grid.hpp"
#include "hydro/packed_harmonics.hpp"
#include "charts/pack_roots.hpp"
#include "packs/manager.hpp"
#include "platform/files.hpp"

#include <osea/reader.hpp>
#include <array>
#include <bit>
#include <cmath>
#include <fstream>
#include <iostream>
#include <set>
#include <sstream>
#include <stdexcept>
#include <zstd.h>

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

// Exercise the disk layouts without linking any source importer or preparation path.
std::vector<unsigned char> decode(const sqlite::Statement& row, int column) {
    const auto bytes = row.blob(column);
    const auto n = ZSTD_getFrameContentSize(bytes.data(), bytes.size());
    expect(n > 0 && n <= (16u << 20), "Invalid reference frame");
    std::vector<unsigned char> result(n);
    expect(ZSTD_decompress(result.data(), result.size(), bytes.data(), bytes.size()) == n, "Frame decode failed");
    return result;
}

void inspectHarmonics(sqlite3* hydro) {
    using namespace chart::hydro;
    using namespace std::chrono;
    const auto start=sys_days{2026y/December/31};
    sqlite::Statement rows(hydro,"SELECT id,product,subordinate FROM bounds JOIN stations USING(id) "
        "WHERE x0<=10000000 AND x1>=10000000 AND y0<=20000000 AND y1>=20000000 ORDER BY id");
    for (int id=101;id<=104;++id) {
        expect(rows.row() && rows.integer(0)==id,"Missing indexed harmonic site");
        Station station{};
        station.product=rows.integer(1)==4 ? Product::tide : Product::current;
        station.subordinate=rows.integer(2)!=0;
        const auto series=evaluateHarmonics(hydro,id,station,start,1);
        const auto& samples=series.samples;
        if (id==101 || id==103) {
            expect(samples.size()==577 && samples.front().utc==start && samples[288].utc==start+24h,
                   "Incorrect harmonic time range");
            const float offset=id==101 ? 1.f : 0.f;
            expect(samples.front().value==offset+2 && samples[72].value==offset-2 &&
                   samples[288].value==offset+1,"Wrong harmonic phase, direction or annual factor");
        } else if (id==102) {
            const auto high=std::ranges::find_if(series.events,[&](const Event& e) {
                return e.type==EventType::high && e.utc==start+30min;
            });
            expect(samples.empty() && high!=series.events.end() && high->value==7,
                   "Wrong subordinate time or level correction");
        } else {
            const auto slack=[&](auto when) {
                return std::ranges::any_of(series.events,[&](const Event& e) {
                    return e.type==EventType::slack && e.utc==when;
                });
            };
            expect(samples.empty() && slack(start+3h) && !slack(start+9h),
                   "Missing slack correction treated as zero");
        }
    }
    expect(!rows.row(),"Unexpected harmonic site");
    std::cout<<"Verified installed harmonic levels, currents and subordinate corrections\n";
}

void inspectSupport(const fs::path& directory) {
    const auto heights = db(directory / "noaa-east-3d/ci-1/normalized-terrain-v5/pack.sqlite3");
    sqlite::Statement terrain(heights.get(), "SELECT samples FROM terrain_tiles WHERE generation='bbn-pack-v5'"
        " AND zoom=0 AND x=0 AND y=0 AND source='fixture' AND error=13.75");
    expect(terrain.row(), "Missing terrain root");
    const auto samples = decode(terrain,0);
    chart::HeightTile tile;
    expect(samples.size()>=3+chart::pack_grid::size &&
           chart::pack_grid::decode(std::span(samples).subspan(3,chart::pack_grid::size),tile) &&
           tile.elevations[35]==chart::HeightTile::noData &&
           tile.classification[36]==chart::TerrainSurface::water &&
           tile.classification[37]==chart::TerrainSurface::drying &&
           tile.classification[38]==chart::TerrainSurface::land, "Terrain halo or class mismatch");

    sqlite::Statement children(heights.get(),
        "SELECT x,y,samples FROM terrain_tiles WHERE generation='bbn-pack-v5' AND zoom=1 ORDER BY y,x");
    for (int i=0; i<4; ++i) {
        expect(children.row() && children.integer(0)==i%2 && children.integer(1)==i/2,
               "Missing child terrain coordinate");
        expect(decode(children,2).size()==samples.size(),"Child terrain layout differs from parent");
    }
    expect(!children.row(), "Duplicate terrain child");
    int level = 1;
    for (auto name : {"low","medium","high","full"}) {
        const auto mesh = db(directory / "world-shapes/ci-1/basemap/prepared" / name / "mesh.sqlite");
        expect(count(mesh.get(),"SELECT resolution FROM metadata")==level++, "Wrong basemap level");
        sqlite::Statement frames(mesh.get(),"SELECT vertices,payload FROM frames ORDER BY ordinal");
        int vertices = 0;
        while (frames.row()) {
            const int n = static_cast<int>(frames.integer(0));
            expect(n>0 && decode(frames,1).size()==std::size_t(n)*8, "Wrong basemap frame layout");
            vertices+=n;
        }
        expect(vertices>0 && vertices==count(mesh.get(),"SELECT vertices FROM metadata"), "Missing basemap geometry");
    }

    const auto folder=directory/"tides-currents/ci-1/hydro";
    const auto hydro=db(folder/"hydro.sqlite");
    inspectHarmonics(hydro.get());
    sqlite::Statement prediction(hydro.get(),"SELECT path,start,end,product,external,bin,depth FROM stations s"
        " JOIN bounds b USING(id) JOIN products p ON s.id=p.station JOIN files USING(path)"
        " WHERE b.x0>1799900000 AND b.x1<=1800000000 AND b.y0<=450000000 AND b.y1>=450000000"
        " AND p.kind=0 ORDER BY product,bin");
    static_assert(std::endian::native==std::endian::little && sizeof(float)==4);
    constexpr int intervals = 90*24*6;
    for (int bin=0; bin<=2; ++bin) {
        expect(prediction.row() && prediction.integer(3)==(bin ? 1 : 0) &&
               prediction.text(4)==(bin ? "C" : "T") && prediction.integer(5)==bin, "Missing hydro station or bin");
        if (bin) expect(std::abs(prediction.real(6)-3.048*bin)<0.001,"Wrong current depth");
        const auto name=prediction.text(0);
        expect(name.starts_with("noaa/") && name.size()==25 && name.ends_with(".bin") &&
               name.substr(5,16).find_first_not_of("0123456789abcdef")==std::string::npos,"Invalid prediction path");
        std::ifstream input(folder/name,std::ios::binary);
        constexpr std::int64_t start=1767225600;
        expect(prediction.integer(1)==start && prediction.integer(2)==start+intervals*600, "Wrong time range");
        for (int i=0;i<=intervals;++i) {
            std::int64_t utc{};
            std::array<float,2> components{};
            input.read(reinterpret_cast<char*>(&utc),8);
            input.read(reinterpret_cast<char*>(components.data()),8);
            const float signal=float(i%144-72)/64.f;
            expect(input && utc==start+i*600 && components[0]==(bin ? signal*bin : signal) &&
                   components[1]==(bin ? -signal/float(bin) : 0.f), "Hydro sample mismatch");
        }
        expect(input.peek()==EOF,"Trailing predictions");
    }
    expect(!prediction.row(),"Duplicate tide or current prediction");
    std::cout<<"Decoded terrain, four basemap levels and 90 days of tides and two current bins\n";
}

void inspect(const fs::path& directory) {
    chart::setPackRoot(directory);
    inspectSupport(directory);
    const auto roots = chart::vectorPackRoots("noaa-");
    expect(roots.size() == 1, "Missing active vector pack");
    const auto& pack = roots.front();
    for (auto name : {"routing.sqlite","depths.sqlite"}) {
        const auto index = db(pack / name);
        sqlite::Statement schema(index.get(),"PRAGMA user_version");
        expect(schema.row() && schema.integer(0)==5,"Missing compact chart index");
    }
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
    const auto dutch = osea::Catalog::open("reference/osea/catalog.json");
    expect(dutch.tiles.size() == 2 && dutch.tiles[0].band == 4 && dutch.tiles[1].band == 5 &&
           dutch.tiles[0].depthDatum == "mixed" && dutch.tiles[1].depthSha256 == dutch.tiles[0].depthSha256 &&
           dutch.metadata.at("hydrography").size() == 5, "Lost Dutch depth sources or shared views");
    dutch.verifyDepths();
    std::cout << "Verified five synthetic Dutch OSEA sources with NAP and LAT datums\n";
    unsigned portrayalChecks = 0;
    auto run = [&](const fs::path& root, const std::vector<std::string>& args) {
        // Exercise the viewer's catalogue fingerprint gate without distributing
        // an IHO archive or downloading palettes in the offline reader test.
        chart_api::packs::configure(root, nullptr, [&](const fs::path& source, bool offline, std::stop_token) {
            expect(offline && source.filename() == "reference", "Unexpected symbol dependency source");
            ++portrayalChecks;
        });
        expect(chart_api::packs::run(args, std::cout) == 0, "Pack management operation failed");
    };
    const fs::path initial = "installed";
    const fs::path moved = u8"移動 charts";
    chart_api::packs::configure(initial,nullptr);
    std::ostringstream refusal;
    expect(chart_api::packs::run({"--offline","--install-pack-dir","reference"},refusal)==3,
           "Local installation did not request NOAA assent");
    expect(refusal.str().find("USER AGREEMENT")!=std::string::npos &&
           refusal.str().find("charts.noaa.gov/ENCs/ENCs.shtml")!=std::string::npos,
           "Offline agreement or origin missing");
    expect(!fs::exists(initial/"noaa-east") && !fs::exists(initial/"noaa-east-3d") &&
           !fs::exists(initial/"world-shapes"),"Mixed install activated without assent");
    const std::vector<std::string> batch{"--offline","--install-pack-dir","reference","--accept-noaa-enc"};
    chart_api::packs::configure(initial,nullptr,[](const fs::path&,bool,std::stop_token) {
        throw std::runtime_error("Missing USB symbol catalogue");
    });
    std::ostringstream missing;
    expect(chart_api::packs::run(batch,missing)!=0 && missing.str().find("Missing USB symbol catalogue")!=std::string::npos,
           "Missing offline symbols did not stop installation");
    expect(!fs::exists(initial/"noaa-east") && !fs::exists(initial/"noaa-east-3d") &&
           !fs::exists(initial/"world-shapes"),"Wrote pack data before checking symbols");
    run(initial, batch);
    expect(portrayalChecks == 1, "Missing or repeated portrayal check");
    run(initial, batch);
    expect(portrayalChecks == 2, "Current vector pack did not recheck the local symbol catalogue");
    inspect(initial);
    run(initial, {"--offline", "--verify-packs"});
    expect(portrayalChecks == 2, "Pack verification requested symbols");
    run(initial, {"--offline", "--remove-pack", "tides-currents"});
    run(initial, batch);
    expect(portrayalChecks == 2, "An independent tide install requested symbols for a current chart");
    fs::rename(initial, moved);
    inspect(moved);
    run(moved, {"--offline", "--verify-packs"});

    // Simulate the interval between renaming the extracted directory and
    // activating the revision. No volume or extraction budget is needed.
    const fs::path recovery = "recovery";
    fs::create_directories(recovery);
    fs::rename(moved/"noaa-east",recovery/"noaa-east");
    chart_api::packs::configure(recovery,nullptr);
    std::ostringstream plan;
    expect(chart_api::packs::run({"--offline","--install-pack","reference/noaa-east.manifest.json","--dry-run"},plan)==0 &&
           plan.str().find("download 0, install 0, temporary 0,")!=std::string::npos,
           "Retry double-counted the extracted revision");
    const auto shard=recovery/"noaa-east/ci-1/features.sqlite.part-0.sqlite";
    const auto bytes=fs::file_size(shard);
    std::ofstream(shard,std::ios::binary | std::ios::app) << "corrupt";
    std::ostringstream bad;
    expect(chart_api::packs::run(batch,bad)!=0 && bad.str().find("Activated noaa-east ")==std::string::npos,
           "Reused unverified data during recovery");
    fs::resize_file(shard,bytes);
    run(recovery,batch);
    inspect(recovery);
    return 0;
} catch (const std::exception& failure) {
    std::cerr << failure.what() << '\n';
    return 1;
}
