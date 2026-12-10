/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "raster/bsb_chart.hpp"
#include "raster/brazil_chart_import.hpp"
#include "raster/brazil_chart_inputs.hpp"
#include "raster/raster_generation.hpp"
#include "charts/charts.hpp"
#include "charts/dataset_generation.hpp"
#include "charts/inventory_store.hpp"

#include <archive.h>
#include <archive_entry.h>

#include <array>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string_view>

namespace {

namespace fs = std::filesystem;

void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

template<class Error, class Operation>
void requireError(Operation operation, const char* message) {
    try {
        operation();
    } catch (const Error&) {
        return;
    }
    throw std::runtime_error(message);
}

struct Scratch {
    fs::path path;
    Scratch() {
        auto name = (fs::temp_directory_path() / "bsb-chart-XXXXXX").string();
        require(mkdtemp(name.data()) != nullptr, "Cannot create temporary directory");
        path = name;
    }
    ~Scratch() {
        std::error_code ignored;
        fs::remove_all(path, ignored);
    }
};

void writeWord(std::ostream& output, std::uint32_t value) {
    for (int shift = 24; shift >= 0; shift -= 8) {
        output.put(static_cast<char>((value >> shift) & 0xffU));
    }
}

struct FixtureRelease {
    std::string_view number{"42"};
    std::string_view edition{"2"};
    std::string_view revision{"3"};
    std::string_view editionDate{"01/05/2022"};
    std::string_view notice{"2025-42"};
    std::string_view noticeDate{"05/26/2025"};
};

// An indexed 128 MiB sheet (raw) in two colors. The narrower chart polygon
// crosses the date line and clips the uncharted printed border.
void writePanel(const fs::path& path, std::string_view datum = "WGS 84", std::string_view title = "Fixture chart",
                double westCutline = 179.0, FixtureRelease release = {}) {
    constexpr unsigned rows = 8192;
    std::ofstream output(path, std::ios::binary);
    output <<
        "VER/3.0\r\n"
        "BSB/NA=" << title << ",NU=" << release.number << ",RA=16384,8192,DU=200\r\n"
        "KNP/SC=10000,GD=" << datum << ",PR=MERCATOR,PP=0.0\r\n"
        "    UN=METRES,SD=Test water reference\r\n"
        "CED/SE=" << release.edition << ",RE=" << release.revision << ",ED=" << release.editionDate << "\r\n"
        "NTM/NE=" << release.notice << ",ND=" << release.noticeDate << "\r\n"
        "OST/1\r\n"
        "IFM/2\r\n"
        "RGB/1,220,20,30\r\n"
        "RGB/2,40,230,50\r\n"
        "REF/1,0,0,2,178\r\n"
        "REF/2,16384,0,2,-178\r\n"
        "REF/3,0,8192,-2,178\r\n"
        "REF/4,16384,8192,-2,-178\r\n"
        "PLY/1,1," << westCutline << "\r\nPLY/2,1,-179\r\nPLY/3,-1,-179\r\nPLY/4,-1," << westCutline << "\r\n";
    output.write("\x1a\x00\x02", 3);

    std::vector<std::uint32_t> offsets;
    offsets.reserve(rows);
    for (unsigned line = 1; line <= rows; ++line) {
        offsets.push_back(static_cast<std::uint32_t>(output.tellp()));
        if (line >= 128) output.put(static_cast<char>(0x80U | (line >> 7U)));
        output.put(static_cast<char>(line & 0x7fU));
        // Each run represents 8192 samples: the encoded count is one less.
        output.write("\xa0\xbf\x7f\xc0\xbf\x7f\x00", 7);
    }
    const auto offset = static_cast<std::uint32_t>(output.tellp());
    for (const auto line : offsets) writeWord(output, line);
    writeWord(output, offset);
    require(static_cast<bool>(output), "Cannot write synthetic KAP file");
}

chart::Bounds projected(double west, double south, double east, double north) {
    const auto lower = chart::mercator(west, south);
    const auto upper = chart::mercator(east, north);
    return {lower.x, lower.y, upper.x, upper.y};
}

bool pixel(const chart::Raster& raster, unsigned x, unsigned y, std::array<std::uint8_t, 4> expected) {
    const auto start = raster.rgba.begin() + 4 * (y * raster.width + x);
    return std::equal(expected.begin(), expected.end(), start);
}

void testBsbWindow() {
    const Scratch scratch;
    const auto path = scratch.path / "bw42.KAP";
    writePanel(path);
    const chart::ResourceManager resources({
        .cpuBytes = 4 * 1024 * 1024,
        .temporaryBytes = 2 * 1024 * 1024
    });
    auto panel = chart::BsbChart::open(path, &resources);
    const auto& m = panel->metadata();
    require(m.title == "Fixture chart" && m.chartNumber == "42" && m.edition == "2" && m.revision == "3" &&
        m.editionDate == "01/05/2022" && m.notice == "2025-42" && m.noticeDate == "05/26/2025" &&
        m.soundingDatum == "Test water reference" && m.compilationScale == 10'000, "BSB metadata changed");
    require(m.columns == 16384 && m.rows == 8192 && !m.coverage.wkb.empty() &&
        m.coverage.envelope.east - m.coverage.envelope.west == 2.0, "Invalid date line coverage");

    auto window = panel->readWindow(projected(178.5, -1.5, 181.5, 1.5), 60, 60);
    require(window.has_value(), "No raster image");
    require(pixel(window->raster, 5, 30, {0, 0, 0, 0}) &&
        pixel(window->raster, 25, 4, {0, 0, 0, 0}) &&
        pixel(window->raster, 20, 30, {220, 20, 30, 255}) &&
        pixel(window->raster, 40, 30, {40, 230, 50, 255}) &&
        pixel(window->raster, 55, 30, {0, 0, 0, 0}), "Raster georeferencing, color or cutline incorrect");
    require(window->memory.bytes() == 60 * 60 * 4, "Result does not retain managed memory");

    auto repeated = panel->readWindow(projected(-181.5, -1.5, -178.5, 1.5), 60, 60);
    require(repeated && repeated->raster.rgba == window->raster.rgba, "Equivalent world copies disagree");
    auto filtered = panel->readWindow(projected(178.7, -0.1, 181.3, 0.1), 13, 1);
    require(filtered && pixel(filtered->raster, 0, 0, {0, 0, 0, 0}) &&
        pixel(filtered->raster, 1, 0, {220, 20, 30, 128}) &&
        pixel(filtered->raster, 6, 0, {130, 125, 40, 255}),
        "Downsampling must blend chart ink and retain cutline coverage without darkening its edge");
    auto decimated = panel->readWindow(projected(179.96, -0.1, 180.2, 0.1), 1, 1);
    require(decimated && pixel(decimated->raster, 0, 0, {85, 178, 45, 255}),
        "A heavily downsampled pixel lost ink near the edge of its source footprint");
    auto enlarged = panel->readWindow(projected(179.99999, -0.00001, 180.00001, 0.00001), 1, 1);
    require(enlarged && (pixel(enlarged->raster, 0, 0, {220, 20, 30, 255}) ||
        pixel(enlarged->raster, 0, 0, {40, 230, 50, 255})),
        "Enlarging a chart must keep the original palette colors");

    const auto measured = resources.snapshot();
    require(measured.peakCpuBytes < 3 * 1024 * 1024 && measured.temporaryBytes == 0,
            "A raster window used sheet-sized memory or leaked a reservation");

    std::stop_source cancelled;
    cancelled.request_stop();
    require(!panel->readWindow(window->raster.bounds, 60, 60, cancelled.get_token()) &&
            !chart::BsbChart::open(path, &resources, cancelled.get_token()), "BSB cancellation ignored");
    requireError<std::invalid_argument>([&] {
        (void)panel->readWindow(window->raster.bounds, chart::maxBsbWindowEdge + 1, 60);
    }, "Oversized raster window was accepted");
    requireError<chart::ResourcePressure>([&] {
        (void)panel->readWindow(window->raster.bounds, 2048, 1024);
    }, "Raster allocation ignored the resource manager");

    const auto latin1 = scratch.path / "latin1.KAP";
    writePanel(latin1, "WGS 84", "Bah\xED" "a");
    require(chart::BsbChart::open(latin1)->metadata().title == "Bahía", "KAP title was not converted to UTF-8");

    const auto unknown = scratch.path / "unknown.KAP";
    writePanel(unknown, "CORREGO ALEGRE");
    requireError<std::runtime_error>([&] { (void)chart::BsbChart::open(unknown); },
                                     "Unsupported datum was treated as WGS84");
}


void writePackage(const fs::path& package, std::initializer_list<std::pair<const char*, fs::path>> members) {
    const std::unique_ptr<archive, decltype(&archive_write_free)> writer(archive_write_new(), archive_write_free);
    require(static_cast<bool>(writer), "Cannot allocate fixture archive writer");
    if (package.extension() == ".xz") {
        require(archive_write_add_filter_xz(writer.get()) == ARCHIVE_OK &&
                archive_write_set_format_pax_restricted(writer.get()) == ARCHIVE_OK, "Cannot create fixture tar.xz");
    } else {
        require(archive_write_set_format_zip(writer.get()) == ARCHIVE_OK, "Cannot create fixture ZIP");
    }
    require(archive_write_open_filename(writer.get(), package.c_str()) == ARCHIVE_OK, "Cannot open fixture archive");
    for (const auto& [member, path] : members) {
        std::ifstream input(path, std::ios::binary);
        const std::string contents((std::istreambuf_iterator<char>(input)), {});
        require(!contents.empty(), "Cannot read fixture panel");
        const std::unique_ptr<archive_entry, decltype(&archive_entry_free)> entry(archive_entry_new(), archive_entry_free);
        archive_entry_set_pathname(entry.get(), member);
        archive_entry_set_filetype(entry.get(), AE_IFREG);
        archive_entry_set_perm(entry.get(), 0644);
        archive_entry_set_size(entry.get(), contents.size());
        require(archive_write_header(writer.get(), entry.get()) == ARCHIVE_OK &&
            archive_write_data(writer.get(), contents.data(), contents.size()) ==
                static_cast<la_ssize_t>(contents.size()) &&
            archive_write_finish_entry(writer.get()) == ARCHIVE_OK, "Cannot write fixture archive member");
    }
    require(archive_write_close(writer.get()) == ARCHIVE_OK, "Cannot close fixture archive");
}

void testRasterGeneration() {
    using namespace chart;
    const Scratch scratch;
    const auto panel = scratch.path / "fixture.KAP";
    auto cache = scratch.path / "cache";
    fs::create_directory(cache);
    writePanel(panel);
    const auto inset = scratch.path / "inset.KAP";
    writePanel(inset, "WGS 84", "Fixture inset", 179.11);
    const auto package = scratch.path / "sheet.zip";
    writePackage(package, {{"edition-2/base.KAP", panel}, {"edition-2/00-inset.kap", inset}});
    const ResourceManager resources({.cpuBytes = 24 * 1024 * 1024, .temporaryBytes = 12 * 1024 * 1024});
    validateRasterPackage(package, {}, &resources);
    InventoryStore store(cache / "chart-inventory.sqlite");
    ProviderCell cell;
    cell.cell = "42";
    cell.title = "Test sheet";
    cell.producer = "Test hydrographic office";
    cell.packageId = "42";
    cell.packageVersion = "package-1";
    cell.coverage = {{179, -1, 181, 1}};
    cell.provider = ChartProvider::peru;
    const auto region = projected(179.1, -0.1, 180.9, 0.1);
    const ChartMeshRequest request{ChartPageRequest{region, region, 2'000}};
    const auto digest = encSourcesFingerprint({package}, {}, {}, cache);
    auto chart = loadRasterGeneration(cell, package, digest, cache, store, {}, request, false, 2, &resources, {});
    require(chart && chart->generation && chart->rasterPage && chart->encSource.path.empty() && chart->tiles.empty(),
        "A raster publication reported ENC features or lacked a raster page or lease");
    const auto& page = *chart->rasterPage;
    require(page.title == "Test sheet" && page.producer == cell.producer && page.edition == "2" &&
        page.revision == "3" && page.publicationDate == "01/05/2022" && !page.notice.empty() && !page.terms.empty(),
        "Raster publication dropped publisher or edition metadata");
    require(page.raster.bounds.contains(region) && page.raster.width < 120 && page.raster.height < 20 &&
        page.metresPerPixel == 2'000 && page.requestedMetresPerPixel == 2'000 &&
        chart->managedMemory->bytes() >= page.raster.rgba.size(),
        "Viewport preparation did not bound or account raster sampling");
    require(page.raster.rgba[3] == 255, "A partial inset cutline erased the opaque panel beneath it");
    const auto active = store.active("installed", cell.id());
    require(active && active->standard == "BSB/KAP" && active->polygons.size() == 2 &&
        active->cell.fingerprint != digest && datasetGenerationFingerprint(active->cell.fingerprint),
        "Raster generation did not publish exact panel coverage or immutable identity");
    require(fs::remove(package), "Could not remove downloaded package alias");

    ChartMeshRequest tightBudget = request;
    tightBudget.viewport->preferred = projected(179.0, -0.2, 181.0, 0.2);
    tightBudget.residentLimit = 5'000;
    const auto smallerPage = loadPublishedRaster(*active, cache, tightBudget, false, 3, &resources, {});
    require(smallerPage && smallerPage->rasterPage->raster.bounds == page.raster.bounds &&
        smallerPage->rasterPage->raster.rgba == page.raster.rgba,
        "Raster paging downsampled the visible pixel grid to retain speculative margins");

    auto published = loadPublishedRaster(*active, cache, request, false, 3, &resources, {});
    require(published && published->portrayalRevision == 3 &&
        published->rasterPage->raster.rgba == page.raster.rgba,
        "An offline reopen depended on the downloaded alias or changed pixels");
    auto physicalGrid = request;
    const Point origin{region.west + 500, region.north - 750};
    physicalGrid.viewport->rasterGridOrigin = origin;
    const auto aligned = loadPublishedRaster(*active, cache, physicalGrid, false, 3, &resources, {});
    require(aligned && aligned->rasterPage->raster.bounds.contains(region) &&
        aligned->rasterPage->raster.bounds.west == origin.x - 2'000 &&
        aligned->rasterPage->raster.bounds.north == origin.y + 2'000,
        "Raster pages must retain the physical viewport pixel phase across clipped bounds");

    require(fs::remove(published->generation->bundle() / "raster-window.cache"), "Raster page was not cached");
    ChartMeshRequest metadataOnly;
    metadataOnly.metadataOnly = true;
    auto metadata = loadPublishedRaster(*active, cache, metadataOnly, false, 3, &resources, {});
    require(metadata && metadata->rasterPage && metadata->rasterPage->raster.rgba.empty() &&
        metadata->rasterPage->producer == cell.producer, "Metadata-only reopen decoded pixels or lost raster status");
    auto rebuilt = loadPublishedRaster(*active, cache, request, false, 3, &resources, {});
    require(rebuilt && rebuilt->rasterPage->raster.rgba == page.raster.rgba,
        "An offline raster cache miss could not reopen immutable chart panels");

    writePackage(package, {{"../outside.KAP", panel}});
    requireError<std::runtime_error>([&] { validateRasterPackage(package, {}, &resources); },
        "Raster transfer validation accepted traversal in an exchange set");
    const auto broken = scratch.path / "broken.KAP";
    std::ofstream(broken) << "not a chart";
    writePackage(package, {{"edition-3/base.KAP", broken}});
    const auto invalidDigest = encSourcesFingerprint({package}, {}, {}, cache);
    requireError<std::runtime_error>([&] {
        (void)loadRasterGeneration(cell, package, invalidDigest, cache, store, active, request, false, 3, &resources, {});
    }, "Raster publication accepted a malformed panel");
    require(store.active("installed", cell.id())->cell.fingerprint == active->cell.fingerprint,
        "Raster refresh failure replaced the usable published generation");
}

void writeBrazilSheet(const fs::path& folder, FixtureRelease release) {
    fs::create_directories(folder);
    const auto descriptor = folder / "1501.BsB";
    {
        std::ofstream bsb(descriptor);
        bsb << "!BSB Electronic Chart.\r\n"
               "CHT/NA=Baia de Guanabara,NU=1501\r\n"
               "K01/NA=Baia de Guanabara,NU=150101,TY=Base,FN=150101.KAP\r\n"
               "K02/NA=Inset,NU=150102,TY=Inset,FN=150102.KAP\r\n";
        require(static_cast<bool>(bsb), "Cannot write Brazil sheet descriptor");
    }
    release.number = "150101";
    writePanel(folder / "150101.kap", "WGS 84", "Baia de Guanabara", 179.0, release);
    release.number = "150102";
    writePanel(folder / "150102.KAP", "WGS 84", "Inset", 179.11, release);
}

void testBrazilRasterImport() {
    using namespace chart;
    const Scratch scratch;
    const auto cache = scratch.path / "cache";
    const auto opencpn = scratch.path / "OpenCPN" / "RNC" / "BRASIL";
    const auto folder = opencpn / "PORTOS" / "GUANABARA";
    writeBrazilSheet(folder, {});
    const auto unrelated = opencpn / "readme.pdf";
    std::ofstream(unrelated) << "Ignore other OpenCPN files";
    const auto sheets = discoverBrazilRasterSheets(opencpn);
    require(sheets.size() == 1 && sheets.front().chartNumber == "1501" && sheets.front().files.size() == 3,
        "OpenCPN folder did not group both KAP panels with their mixed-case BSB descriptor");

    const ResourceManager resources({.cpuBytes = 24 * 1024 * 1024, .temporaryBytes = 12 * 1024 * 1024});
    std::ostringstream report;
    const auto imported = importBrazilRasterCharts(sheets, cache, report, &resources);
    const auto published = report.str();
    require(imported.imported == 1 && imported.retained == 0 && imported.rejected == 0 &&
            published.find("01/05/2022") != std::string::npos && published.find("05/26/2025") != std::string::npos,
        "Headless import did not report per-sheet edition and notice dates");
    InventoryStore store(cache / "chart-inventory.sqlite");
    const auto active = store.active("installed", "brasil:1501");
    require(active && isImportedBrazilRaster(*active) && active->standard == "BSB/KAP" && active->polygons.size() == 2 &&
            active->cell.edition == "2" && active->cell.update == "3" && active->issueDate == "01/05/2022" &&
            active->updateDate == "05/26/2025", "Import lost the published chart's identity, coverage or dates");

    const auto again = importBrazilRasterCharts(sheets, cache, report, &resources);
    require(again.imported == 0 && again.retained == 1 && again.rejected == 0 &&
            store.active("installed", "brasil:1501")->publication == active->publication,
        "Importing identical charts again changed the active publication");

    const auto stale = scratch.path / "older";
    writeBrazilSheet(stale, {.notice = "2025-41", .noticeDate = "05/19/2025"});
    const auto older = importBrazilRasterCharts(discoverBrazilRasterSheets(stale), cache, report, &resources);
    require(older.imported == 0 && older.retained == 1 && older.rejected == 0 &&
            store.active("installed", "brasil:1501")->cell.fingerprint == active->cell.fingerprint,
        "An older Notice to Mariners replaced the current edition of the imported chart");

    const auto current = scratch.path / "newer";
    writeBrazilSheet(current, {.notice = "2025-43", .noticeDate = "06/02/2025"});
    const auto newer = importBrazilRasterCharts(discoverBrazilRasterSheets(current), cache, report, &resources);
    const auto updated = store.active("installed", "brasil:1501");
    require(newer.imported == 1 && newer.rejected == 0 && updated &&
            updated->cell.fingerprint != active->cell.fingerprint && updated->updateDate == "06/02/2025",
        "A newer notice date did not activate a new chart generation");

    const auto invalid = scratch.path / "broken.KAP";
    std::ofstream(invalid) << "not a chart";
    const std::array damaged{BrazilRasterSheetInputs{"1501", {invalid}}};
    const auto broken = importBrazilRasterCharts(damaged, cache, report, &resources);
    require(broken.imported == 0 && broken.rejected == 1 &&
            store.active("installed", "brasil:1501")->publication == updated->publication,
        "A malformed local chart replaced a usable raster generation");

    fs::remove_all(opencpn);
    fs::remove_all(current);
    ChartSources sources;
    sources.cacheDirectory = cache;
    sources.enableNoaa = false;
    sources.providers = {ChartProvider::brasil};
    sources.remoteCells = {"brasil:1501"};
    sources.offline = true;
    const auto view = projected(179.1, -0.1, 180.9, 0.1);
    sources.meshRequest.viewport = ChartPageRequest{view, view, 2'000};
    std::vector<Chart> charts;
    streamCharts(sources, [&](Chart chart) { charts.push_back(std::move(chart)); });
    require(charts.size() == 1 && charts.front().rasterPage && !charts.front().rasterPage->raster.rgba.empty() &&
            charts.front().rasterPage->publicationDate == "01/05/2022" &&
            charts.front().rasterPage->notice == "2025-43 | 06/02/2025",
        "The normal offline viewer needed the imported source folder or a publisher catalog to open the chart");

    charts.clear();
    sources.providerCatalogue = openInstalledBrazilRasterCatalogue(cache);
    sources.offline = false;
    streamCharts(sources, [&](Chart chart) { charts.push_back(std::move(chart)); });
    require(charts.size() == 1 && charts.front().rasterPage && !charts.front().rasterPage->raster.rgba.empty(),
        "Normal online loading could not use an installed-only raster without downloading it");
}

void testBrazilSnapshotInput() {
    using namespace chart;
    const Scratch scratch;
    const auto source = scratch.path / "source";
    writeBrazilSheet(source, {});
    const auto package = scratch.path / "br_rnc-fixture.tar.xz";
    writePackage(package, {{"PORTOS/1501.BsB", source / "1501.BsB"},
        {"PORTOS/150101.kap", source / "150101.kap"}, {"PORTOS/150102.KAP", source / "150102.KAP"},
        {"manual.pdf", source / "1501.BsB"}});
    const auto extracted = scratch.path / "extracted";
    extractBrazilRasterSnapshot(package, extracted);
    const auto sheets = discoverBrazilRasterSheets(extracted);
    require(sheets.size() == 1 && sheets.front().chartNumber == "1501" && sheets.front().files.size() == 3 &&
            !fs::exists(extracted / "manual.pdf"), "Snapshot extraction did not preserve just the raster inputs");

    const auto zip = scratch.path / "wrong-format.zip";
    writePackage(zip, {{"150101.kap", source / "150101.kap"}});
    requireError<std::runtime_error>([&] { extractBrazilRasterSnapshot(zip, scratch.path / "bad"); },
                                     "Brazil snapshot input accepted an unsupported container");
}

} // namespace

int main() try {
    testBsbWindow();
    testRasterGeneration();
    testBrazilRasterImport();
    testBrazilSnapshotInput();
    return 0;
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
