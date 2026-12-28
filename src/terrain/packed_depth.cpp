// Copyright (c) 2026 Mikhail Grushinskiy
#include "terrain/packed_depth.hpp"
#include "charts/feature_store.hpp"
#include "charts/spatial_metadata.hpp"
#include "downloader/enc_archive.hpp"
#include "enc/chart_observations.hpp"
#include "sqlite/sqlite.hpp"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <iostream>
#include <set>

namespace chart {
namespace fs = std::filesystem;

std::optional<double> chartLowWaterPlane(std::string_view notes) {
    // NOAA's Great Lakes exchange sets include the plane in the chart notes.
    constexpr std::string_view label = "(Low Water Datum) ";
    std::optional<double> plane;
    while (true) {
        auto pos = notes.find(label);
        if (pos == notes.npos) return plane;
        notes.remove_prefix(pos + label.size());
        auto line = notes.substr(0, notes.find_first_of("\r\n"));
        double z{};
        const auto [end, ec] = std::from_chars(line.data(), line.data() + line.size(), z);
        if (ec != std::errc{} || !(z > 0 && z < 200) ||
            !line.substr(end - line.data()).starts_with(" meters") ||
            line.find("International Great Lakes Datum (1985)") == line.npos) continue;
        if (plane && *plane != z) return {};
        plane = z;
    }
}

namespace {
std::optional<double> lakePlane(const fs::path& archive) {
    const auto files = readChartArchiveManifest(archive);
    std::vector<fs::path> notes;
    for (const auto& f : files.files)
        if (f.path.extension() == ".TXT" && f.path.filename() != "USERAGREEMENT.TXT" && f.size <= 2u << 20)
            notes.push_back(f.path);
    std::set<double> planes;
    if (!notes.empty()) visitChartArchiveFiles(archive, files, notes, [&](const auto& file, const auto& read) {
        std::string text(file.size, '\0');
        for (std::size_t n = 0; n < text.size();) {
            auto count = read(text.data() + n, text.size() - n);
            if (!count) throw std::runtime_error("Truncated chart notes");
            n += count;
        }
        if (auto z = chartLowWaterPlane(text)) planes.insert(*z);
    });
    if (planes.size() != 1) return {};
    return *planes.begin();
}

// Keep geographic WKB at source precision. Rasterizing it at the regional
// pyramid's maximum zoom would discard soundings less than ~300 m apart.
constexpr std::array<std::string_view, 15> classes{
    "M_COVR","M_SDAT","LNDARE","UNSARE","DEPARE","DRGARE","DEPCNT","SOUNDG",
    "osea:DataCoverage","osea:LandArea","osea:UnsurveyedArea","osea:DepthArea",
    "osea:DredgedArea","osea:DepthContour","osea:Sounding"};
constexpr std::array<std::string_view, 7> equivalent{
    "M_COVR","LNDARE","UNSARE","DEPARE","DRGARE","DEPCNT","SOUNDG"};
}

void exportChartDepths(const fs::path& installed, const fs::path& output) {
    if (fs::exists(output)) throw std::runtime_error("Depth index already exists");
    auto inventory = sqlite::open((installed/"chart-inventory.sqlite").string().c_str(), SQLITE_OPEN_READONLY);
    sqlite::Statement rows(inventory.get(),
        "SELECT h.identity,r.source,r.member,r.fingerprint,r.band FROM head h JOIN revision r ON r.id=h.active "
        "WHERE h.collection='installed' ORDER BY r.band,h.identity");
    FeatureStore store(installed/"features.sqlite", FeatureStore::Mode::readOnly);
    auto db = sqlite::open(output.string().c_str(), SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE);
    sqlite::Transaction tx(db.get());
    sqlite::execute(db.get(), R"(
        PRAGMA user_version=1;
        CREATE TABLE cells(id INTEGER PRIMARY KEY,name TEXT UNIQUE,fingerprint TEXT,band INTEGER,datum TEXT,plane REAL);
        CREATE TABLE shapes(id INTEGER PRIMARY KEY,cell INTEGER,kind TEXT,a REAL,b REAL,wkb BLOB,datum TEXT);
        CREATE VIRTUAL TABLE bounds USING rtree(id,w,e,s,n);
    )");
    sqlite::Statement cell(db.get(), "INSERT INTO cells VALUES(?,?,?,?,?,?)");
    sqlite::Statement shape(db.get(), "INSERT INTO shapes VALUES(?,?,?,?,?,?,?)");
    sqlite::Statement box(db.get(), "INSERT INTO bounds VALUES(?,?,?,?,?)");
    std::int64_t cells{}, shapes{}, lakes{}, missing{};
    while (rows.row()) {
        const DatasetVersionRef version{rows.text(1),rows.text(2),rows.text(3)};
        const auto records = store.records(version);
        if (!records) throw std::runtime_error("Missing installed features for " + rows.text(0));
        const auto& m = records->metadata;
        const bool community = rows.textView(0).starts_with("openseamap:");
        const bool lake = !community && m.depthDatum == "25";
        std::optional<double> plane;
        if (lake) {
            plane = lakePlane(installed / version.source);
            if (plane) ++lakes;
            else ++missing;
        } else if (community || m.depthDatum == "12" || m.depthDatum == "3" || m.depthDatum == "23") {
            plane = 0; // Visual coastal approximation only, never a datum conversion.
        }
        if (m.depthUnits != "m" || m.horizontalCrs != "EPSG:4326") plane.reset();
        const auto datum = community ? m.depthDatum : "S57:" + m.depthDatum;
        const auto start = shapes;
        ++cells;
        sqlite::execute(db.get(),"SAVEPOINT chart");
        if (plane) records->replaySourceTypes(classes, ChartRecordLinks::optional,
            [&](const ChartFeature& f, std::size_t) {
                if (!plane) return;
                std::string_view kind = f.sourceType;
                const auto number = [&](std::string_view key) { return chartNumber(chartAttribute(f,{key})); };
                if (kind == "M_SDAT") {
                    const auto local = number("VERDAT");
                    if (!local || std::to_string(int(*local)) != m.depthDatum) plane.reset();
                    return;
                }
                if (!f.bounds || f.geometry.empty()) return;
                if (community) {
                    auto it = std::ranges::find(classes, kind);
                    if (it < classes.begin()+8 || it == classes.end()) return;
                    kind = equivalent[it - classes.begin() - 8];
                    // OSEA's background UNSARE is the wet clipping mask for
                    // supplemental bathymetry, not a gap in those surveys.
                    if (kind == "UNSARE" && !f.scaleMinimum) return;
                }
                std::optional<double> a,b;
                if (kind == "M_COVR") a = community ? std::optional<double>(1) : number("CATCOV");
                if (kind == "SOUNDG") {
                    const auto* q = chartAttribute(f,{"QUASOU"});
                    if (encodedObservationCode(q ? &q->value() : nullptr,
                        [](auto code) { return code == 2 || code == 5 || code == 7; })) return;
                }
                if (kind == "DEPCNT") a = number("VALDCO");
                if (kind == "DEPARE" || kind == "DRGARE") {
                    a = number("DRVAL1");
                    b = number("DRVAL2");
                }
                shape.bind(1,++shapes);
                shape.bind(2,cells);
                shape.bind(3,kind);
                if (a) shape.bind(4,*a); else shape.bindNull(4);
                if (b) shape.bind(5,*b); else shape.bindNull(5);
                shape.bind(6,sqlite::Bytes(f.geometry));
                const auto* reference = chartAttribute(f,{"osea:datum"});
                if (reference) {
                    const auto name = attributeText(reference->value());
                    if (name.empty() || name == "unknown" || name.find("unverified") != name.npos ||
                        name == "Unverified survey reference") {
                        --shapes;
                        return;
                    }
                    shape.bind(7,name);
                } else shape.bind(7,community ? "" : datum);
                shape.run();
                box.bind(1,shapes);
                box.bind(2,f.bounds->minX); box.bind(3,f.bounds->maxX);
                box.bind(4,f.bounds->minY); box.bind(5,f.bounds->maxY);
                box.run();
            }, {});
        if (!plane) {
            sqlite::execute(db.get(),"ROLLBACK TO chart");
            shapes = start;
        }
        sqlite::execute(db.get(),"RELEASE chart");
        cell.bind(1,cells); cell.bind(2,rows.textView(0)); cell.bind(3,version.fingerprint);
        cell.bind(4,rows.integer(4)); cell.bind(5,datum);
        if (plane) cell.bind(6,*plane); else cell.bindNull(6);
        cell.run();
    }
    if (!cells || !shapes) throw std::runtime_error("No chart relief records");
    tx.commit();
    std::cout << "Chart relief: " << cells << " cells, " << shapes << " shapes, " << lakes
              << " IGLD85 planes, " << missing << " unresolved IGLD85 charts\n";
}
} // namespace chart
