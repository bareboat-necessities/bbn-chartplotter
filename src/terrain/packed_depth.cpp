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
#include <map>

namespace chart {
namespace fs = std::filesystem;

namespace {
void collectPlanes(std::string_view notes, std::set<double>& planes) {
    constexpr std::string_view label = "(Low Water Datum)";
    constexpr std::string_view reference = "International Great Lakes Datum (1985)";
    while (true) {
        const auto pos = notes.find(label);
        if (pos == notes.npos) return;
        notes.remove_prefix(pos + label.size());
        auto line = notes.substr(0, notes.find_first_of("\r\n"));
        const auto end = line.find(reference);
        if (end == line.npos || line.find("sloping") != line.npos) continue;
        line = line.substr(0,end);
        // NOAA uses "176.0 meters", "176 m.", "176m", and sometimes
        // gives feet first. Prefer the stated metric value in each pair.
        while (!line.empty()) {
            auto part = line.substr(0,line.find(';'));
            line.remove_prefix(std::min(part.size()+1,line.size()));
            std::optional<double> feet;
            bool metric{};
            while (!part.empty()) {
                const auto p = part.find_first_of("0123456789");
                if (p == part.npos) break;
                part.remove_prefix(p);
                double z{};
                auto [next, ec] = std::from_chars(part.data(),part.data()+part.size(),z);
                if (ec != std::errc{} || !(z>0)) break;
                part.remove_prefix(next-part.data());
                while (part.starts_with(' ')) part.remove_prefix(1);
                if (part.starts_with("meters") || part=="m" || part.starts_with("m.") ||
                    part.starts_with("m/") || part.starts_with("m ")) {
                    if (z<200) planes.insert(z);
                    metric = true;
                } else if (part.starts_with("ft") || part.starts_with("feet")) {
                    feet = z;
                }
            }
            if (!metric && feet && *feet * .3048 < 200) planes.insert(*feet * .3048);
        }
    }
}
} // namespace

std::optional<double> chartLowWaterPlane(std::string_view notes) {
    std::set<double> planes;
    collectPlanes(notes,planes);
    if (planes.size()!=1) return {};
    return *planes.begin();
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
        collectPlanes(text,planes);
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
        PRAGMA user_version=5;
        CREATE TABLE cells(id INTEGER PRIMARY KEY,name TEXT UNIQUE,fingerprint TEXT,band INTEGER,datum TEXT,plane REAL,source TEXT NOT NULL,member TEXT NOT NULL);
        CREATE TABLE kinds(id INTEGER PRIMARY KEY,name TEXT NOT NULL UNIQUE);
        CREATE TABLE datums(id INTEGER PRIMARY KEY,name TEXT NOT NULL UNIQUE);
        CREATE TABLE shapes(id INTEGER PRIMARY KEY,cell INTEGER NOT NULL,kind INTEGER NOT NULL,
                            ordinal INTEGER NOT NULL CHECK(ordinal>=0),datum INTEGER NOT NULL);
        CREATE VIRTUAL TABLE bounds USING rtree(id,w,e,s,n);
    )");
    sqlite::Statement kindRow(db.get(), "INSERT INTO kinds VALUES(?,?)");
    for (unsigned i=0; i<depthKinds.size(); ++i) {
        kindRow.bind(1,i); kindRow.bind(2,depthKinds[i]); kindRow.run();
    }
    std::map<std::string, std::size_t> datums;
    sqlite::Statement datumRow(db.get(), "INSERT INTO datums VALUES(?,?)");
    sqlite::Statement cell(db.get(), "INSERT INTO cells VALUES(?,?,?,?,?,?,?,?)");
    sqlite::Statement shape(db.get(), "INSERT INTO shapes VALUES(?,?,?,?,?)");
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
        } else if (community || m.depthDatum=="1" || m.depthDatum=="3" || m.depthDatum=="4" ||
                   m.depthDatum=="5" || m.depthDatum=="7" || m.depthDatum=="9" || m.depthDatum=="10" ||
                   m.depthDatum=="12" || m.depthDatum=="14" || m.depthDatum=="15" || m.depthDatum=="23") {
            plane = 0; // Visual coastal approximation only, never a datum conversion.
        }
        const bool metric = m.depthUnits=="m" && m.horizontalCrs=="EPSG:4326";
        if (!metric) plane.reset();
        const auto datum = community ? m.depthDatum : "S57:" + m.depthDatum;
        ++cells;
        // Retain local and sloping river observations even when no absolute
        // bed height can be computed. A local datum can give the reader
        // relative depths on a land DEM without supplying a vertical offset.
        if (metric) records->replaySourceTypes(classes, ChartRecordLinks::optional,
            [&](const ChartFeature& f, std::size_t ordinal) {
                std::string_view kind = f.sourceType;
                const auto number = [&](std::string_view key) { return chartNumber(chartAttribute(f,{key})); };
                if (kind == "M_SDAT") {
                    const auto local = number("VERDAT");
                    if (local && std::to_string(int(*local)) == m.depthDatum) return;
                    // Keep the remainder of the cell, excluding only the
                    // polygon where the sounding datum changes.
                    if (!f.bounds || f.geometry.empty()) plane.reset();
                    kind = "UNSARE";
                }
                if (!f.bounds || f.geometry.empty()) return;
                if (community) {
                    auto it = std::ranges::find(classes, kind);
                    if (it < classes.begin()+8 || it == classes.end()) return;
                    kind = depthKinds[it - classes.begin() - 8];
                    // OSEA's background UNSARE is the wet clipping mask for
                    // supplemental bathymetry, not a gap in those surveys.
                    if (kind == "UNSARE" && !f.scaleMinimum) return;
                }
                if (kind == "SOUNDG") {
                    const auto* q = chartAttribute(f,{"QUASOU"});
                    if (encodedObservationCode(q ? &q->value() : nullptr,
                        [](auto code) { return code == 2 || code == 5 || code == 7; })) return;
                }
                auto name = community ? std::string{} : datum;
                if (const auto* reference = chartAttribute(f,{"osea:datum"})) {
                    name = attributeText(reference->value());
                    if (name.empty() || name == "unknown" || name.find("unverified") != name.npos ||
                        name == "Unverified survey reference") return;
                }
                auto [ref, fresh] = datums.try_emplace(name, datums.size());
                if (fresh) {
                    datumRow.bind(1,ref->second); datumRow.bind(2,name); datumRow.run();
                }
                // Replay reports one-based positions. FeatureStore reads zero-based ordinals.
                auto code = std::ranges::find(depthKinds, kind);
                if (!ordinal || code == depthKinds.end()) throw std::runtime_error("Invalid chart depth reference");
                shape.bind(1,++shapes);
                shape.bind(2,cells);
                shape.bind(3,code-depthKinds.begin());
                shape.bind(4,ordinal-1);
                shape.bind(5,ref->second);
                shape.run();
                box.bind(1,shapes);
                box.bind(2,f.bounds->minX); box.bind(3,f.bounds->maxX);
                box.bind(4,f.bounds->minY); box.bind(5,f.bounds->maxY);
                box.run();
            }, {});
        cell.bind(1,cells); cell.bind(2,rows.textView(0)); cell.bind(3,version.fingerprint);
        cell.bind(4,rows.integer(4)); cell.bind(5,datum);
        if (plane) cell.bind(6,*plane); else cell.bindNull(6);
        cell.bind(7,version.source); cell.bind(8,version.member);
        cell.run();
    }
    if (!cells) throw std::runtime_error("No chart relief records");
    tx.commit();
    std::cout << "Chart relief: " << cells << " cells, " << shapes << " shapes, " << lakes
              << " IGLD85 planes, " << missing << " unresolved IGLD85 charts\n";
}
} // namespace chart
