/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "raster/bsb_chart.hpp"
#include "raster/bsb_filter.hpp"
#include "util/gdal_registration.hpp"

#include <gdal_priv.h>
#include "raster/brazil_chart_import.hpp"
#include "raster/brazil_chart_inputs.hpp"
#include "raster/raster_generation.hpp"
#include "raster/raster_tile_cache.hpp"
#include "charts/chart_plan.hpp"
#include "downloader/peru_raster_catalog.hpp"
#include "charts/charts.hpp"
#include "charts/dataset_generation.hpp"
#include "charts/inventory_store.hpp"
#include "cache/cache_lock.hpp"
#include "scheduler/worker_pool.hpp"

#include <archive.h>
#include <archive_entry.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <future>
#include <iostream>
#include <latch>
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

bool pixel(const chart::Raster& raster, chart::Bounds interior, chart::Point point,
           std::array<std::uint8_t, 4> expected) {
    const auto x = point.x + chart::worldWidth *
        std::round((interior.center().x - point.x) / chart::worldWidth);
    if (x < interior.west || x >= interior.east || point.y < interior.south || point.y >= interior.north) return false;
    const auto column = static_cast<unsigned>((x - raster.bounds.west) * raster.width /
        (raster.bounds.east - raster.bounds.west));
    const auto row = static_cast<unsigned>((raster.bounds.north - point.y) * raster.height /
        (raster.bounds.north - raster.bounds.south));
    return column < raster.width && row < raster.height && pixel(raster, column, row, expected);
}

bool pixel(const chart::ChartRasterPage& page, chart::Point point, std::array<std::uint8_t, 4> expected) {
    return (!page.raster.rgba.empty() && pixel(page.raster, page.raster.bounds, point, expected)) ||
        std::ranges::any_of(page.tiles, [&](const auto& tile) {
            return pixel(tile->raster, tile->bounds, point, expected);
        });
}

bool sameTiles(const chart::ChartRasterPage& original, const chart::ChartRasterPage& reopened) {
    return original.tiles.size() == reopened.tiles.size() &&
        std::ranges::is_permutation(original.tiles, reopened.tiles);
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
    const auto native = panel->readWindow(projected(179.999, -0.0001, 180.001, 0.0001), 128, 16);
    const auto wrapped = panel->readWindow(projected(-180.001, -0.0001, -179.999, 0.0001), 128, 16);
    require(native && wrapped && native->raster.rgba == wrapped->raster.rgba &&
        pixel(native->raster, 16, 4, {220, 20, 30, 255}) && pixel(native->raster, 112, 4, {40, 230, 50, 255}),
        "Native-size Mercator sampling must preserve ink across the date line in both world copies");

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

void testFractionalFootprints() {
    using namespace chart;
    const Scratch scratch;
    const auto path = scratch.path / "cut.KAP";
    writePanel(path);
    auto panel = BsbChart::open(path);
    const auto read = [&](double start, double extent, unsigned n, RasterScaling mode = RasterScaling::smooth) {
        // The fixture spans four degrees and changes ink at source column 8192.
        return panel->readWindow(projected(start, -0.0005, start + extent / 4096, 0.0005), n, 4, {}, mode);
    };
    for (const double span : {1.19, 1.2, 1.21, 1.99, 2.0, 2.01, 2.99, 3.0, 3.01, 6.0}) {
        const auto ink = read(180 - span * 0.3 / 4096, span, 1);
        const auto edge = read(179 - span * 0.4 / 4096, span, 1);
        require(ink && pixel(ink->raster, 0, 1, {94, 167, 44, 255}),
                "Source overlap changed at an integer sampling threshold");
        require(edge && pixel(edge->raster, 0, 1, {220, 20, 30, 153}),
                "Fractional panel coverage darkened a transparent edge");
    }
    for (const auto mode : {RasterScaling::smooth, RasterScaling::detail}) {
        for (const double step : {0.34, 0.63, 1.11, 2.34, 5.36}) {
            const auto west = 180 - 64.33 * step / 4096;
            const auto all = read(west, step * 130, 130, mode);
            const auto a = read(west, step * 66, 66, mode);
            const auto b = read(west + step * 64 / 4096 - 360, step * 66, 66, mode);
            require(all && a && b, "Could not project test footprints");
            for (int row = 0; row < 4; ++row) {
                const auto begin = all->raster.rgba.begin() + row * 130 * 4;
                const auto matches = [&](const Raster& tile, unsigned x) {
                    const auto first = tile.rgba.begin() + row * 66 * 4;
                    return std::equal(first, first + 66 * 4, begin + x * 4);
                };
                require(matches(a->raster, 0) && matches(b->raster, 64),
                        "Adjacent guard texels differ from a single wrapped render");
            }
        }
    }
}

void testFilterKernel() {
    using namespace chart;
    registerGdalDrivers();
    auto* driver = GetGDALDriverManager()->GetDriverByName("MEM");
    require(driver, "No in-memory raster driver");
    const std::unique_ptr<GDALDataset, decltype(&GDALClose)> dataset(
        driver->Create("", 32, 32, 1, GDT_Byte, nullptr), GDALClose);
    auto& band = *dataset->GetRasterBand(1);
    bsb::Palette palette{};
    palette[0] = {255, 255, 255, 255};
    palette[1] = {0, 0, 0, 255};
    palette[2] = {255, 0, 0, 255};
    palette[3] = {0, 0, 255, 0};
    std::array<std::uint8_t, 32 * 32> ink{};
    const auto write = [&] {
        require(band.RasterIO(GF_Write, 0, 0, 32, 32, ink.data(), 32, 32, GDT_Byte, 0, 0) == CE_None,
                "Could not initialize indexed fixture");
        dataset->FlushCache();
    };
    for (int i = 0; i < 32; ++i) std::fill_n(&ink[i * 32], 16, 1);
    write();
    const std::array full{Point{-2, -2}, Point{40, -2}, Point{40, 40}, Point{-2, 40}};
    const auto render = [&](auto project, auto ring, RasterScaling mode, int size = 1) {
        std::vector<Point> grid;
        for (int y = -1; y <= size + 1; ++y) {
            for (int x = -1; x <= size + 1; ++x) grid.push_back(project(x, y));
        }
        Raster output{{}, unsigned(size), unsigned(size), std::vector<std::uint8_t>(size * size * 4)};
        bsb::Scanlines lines(band);
        bsb::FilterBatch serial(nullptr);
        require(bsb::filterStrip(lines, palette, std::move(grid), ring, output, 0, size, mode, {}, {}, serial),
                "Synthetic footprint failed");
        return output;
    };
    const auto skew = [](int x, int y) { return Point{15.0 + x + y, 15.0 + x - y}; };
    require(pixel(render(skew, full, RasterScaling::smooth), 0, 0, {128, 128, 128, 255}),
            "Diamond footprint must integrate the two ink colors equally");
    const std::array triangle{Point{0, 0}, Point{1, 0}, Point{0, 1}};
    require(pixel(render(skew, triangle, RasterScaling::smooth), 0, 0, {0, 0, 0, 128}),
            "A diagonal cutline sampled ink outside its triangle");
    const std::array notch{Point{0, 0}, Point{1, 0}, Point{1, 1}, Point{0.75, 1},
                           Point{0.75, 0.5}, Point{0.25, 0.5}, Point{0.25, 1}, Point{0, 1}};
    palette[0] = palette[1];
    require(pixel(render(skew, notch, RasterScaling::smooth), 0, 0, {0, 0, 0, 191}),
            "Concave panel vertex was rounded to a whole scanline");
    palette[0] = palette[3];
    palette[1] = palette[2];
    require(pixel(render(skew, full, RasterScaling::detail), 0, 0, {255, 0, 0, 128}),
            "Transparent palette ink contaminated the opaque color");

    palette[0] = {255, 255, 255, 255};
    palette[1] = {0, 0, 0, 255};
    ink.fill(0);
    ink[16 * 32 + 16] = 1;
    ink[17 * 32 + 17] = 1;
    ink[14 * 32 + 14] = 2;
    ink[19 * 32 + 19] = 1;
    write();
    const auto triple = [](int x, int y) { return Point{12 + x / 3.0, 12 + y / 3.0}; };
    const auto zoom = render(triple, full, RasterScaling::detail, 27);
    require(pixel(zoom, 7, 7, palette[2]) && pixel(zoom, 13, 13, palette[1]) &&
            pixel(zoom, 16, 16, palette[1]) && pixel(zoom, 22, 22, palette[1]) &&
            pixel(zoom, 19, 19, palette[0]), "Enlargement lost a colored dot, contact, isolated mark or gap");

    // A block F next to a one-pixel stem. A run meeting a square
    // terminal must not round it off or close the one-pixel white gap.
    const auto letter = [&](bool transpose) {
        ink.fill(0);
        for (int y = 13; y < 20; ++y) {
            for (int x = 13; x < 20; ++x) {
                const bool mark = x == 13 || x == 19 || (y == 13 && x <= 17) || (y == 16 && x <= 16);
                ink[transpose ? x * 32 + y : y * 32 + x] = mark;
            }
        }
        write();
        return render(triple, full, RasterScaling::detail, 27);
    };
    const auto upright = letter(false);
    const auto turned = letter(true);
    for (int y = 0; y < 27; ++y) {
        for (int x = 0; x < 27; ++x) {
            require(upright.rgba[4 * (y * 27 + x)] == turned.rgba[4 * (x * 27 + y)],
                    "Transposing a glyph changed its stroke profile");
        }
        require(pixel(upright, 19, y, palette[0]), "Enlargement closed a one-pixel gap");
    }
    require(upright.rgba[4 * (3 * 27 + 17)] < 128 && upright.rgba[4 * (5 * 27 + 17)] < 128,
            "A square terminal lost a corner");
    for (int y = 9; y < 18; ++y) {
        for (int x = 20; x <= 24; ++x) {
            require(pixel(upright, x, y, palette[x > 20 && x < 24]),
                    "A straight one-pixel stem acquired a halo or varying weight");
        }
    }
    const auto fractional = [](int x, int y) { return Point{12 + (x + 0.4) / 3, 12 + (y + 0.4) / 3}; };
    const auto shifted = render(fractional, full, RasterScaling::detail, 27);
    for (int y = 0; y < 9; ++y) {
        for (int x = 0; x < 9; ++x) {
            const bool dark = shifted.rgba[4 * ((3 * y + 1) * 27 + 3 * x + 1)] < 128;
            require(dark == bool(ink[(y + 12) * 32 + x + 12]), "Fractional zoom displaced a glyph center");
        }
    }

    // A magnified footprint crossing an alpha edge needs true coverage.
    ink.fill(3);
    for (int y = 0; y < 32; ++y) std::fill_n(&ink[y * 32], 16, 2);
    write();
    const auto border = [](int x, int y) { return Point{15.8 + 0.4 * x, 12 + 0.4 * y}; };
    require(pixel(render(border, full, RasterScaling::detail), 0, 0, {255, 0, 0, 128}),
            "Filtering introduced color or changed coverage at a transparent edge");
    const auto sliver = [](int x, int y) { return Point{15.55 + 0.5 * x, 12 + 0.5 * y}; };
    require(pixel(render(sliver, full, RasterScaling::detail), 0, 0, {255, 0, 0, 230}),
            "Filtering ignored an alpha edge beyond the texel center");

    // A long step has support beyond a single elevated corner. Smooth
    // along its run and preserve each source center, in both directions.
    for (const bool transpose : {false, true}) {
        for (int y = 0; y < 32; ++y) {
            for (int x = 0; x < 32; ++x) {
                ink[transpose ? x * 32 + y : y * 32 + x] = y >= 15 + (x >= 16);
            }
        }
        write();
        const auto slope = render(triple, full, RasterScaling::smooth, 27);
        const auto red = [&](int x, int y) {
            return slope.rgba[4 * (transpose ? x * 27 + y : y * 27 + x)];
        };
        require(red(12, 11) < red(13, 11) && red(13, 11) < 128 &&
                red(14, 11) > 128 && red(14, 11) < 255,
                "A shallow contour still has a full source-pixel step");
        for (int y = 0; y < 9; ++y) {
            for (int x = 0; x < 9; ++x) {
                const auto color = palette[ink[(y + 12) * 32 + x + 12]];
                require(pixel(slope, 3 * x + 1, 3 * y + 1, color),
                        "Smoothing displaced a source pixel center");
            }
        }
    }
    ink.fill(0);
    ink[19 * 32 + 19] = 1;
    write();
    const auto half = [](int x, int y) { return Point{19.0 + 2 * x, 19.0 + 2 * y}; };
    const auto area = render(half, full, RasterScaling::smooth);
    const auto detail = render(half, full, RasterScaling::detail);
    require(area.rgba[0] == 191 && detail.rgba[0] < 191 && detail.rgba[0] > 135 && detail.rgba[3] == 255,
            "Detail weighting failed to retain fine ink or distorted coverage");

    // The first footprint is identical to the half-scale case. The next
    // one is narrow enough to need enlargement in the same strip.
    const auto mixed = [](int x, int y) {
        return Point{x <= 1 ? 19.0 + 2 * x : 21.0 + 0.2 * (x - 1), 19.0 + 2 * y};
    };
    const auto adjacent = render(mixed, full, RasterScaling::detail, 2);
    require(std::ranges::equal(detail.rgba, std::span(adjacent.rgba).first(4)),
            "Enlarging a neighboring footprint disabled reduction in the same strip");
}

void testBsbReaderReuse() {
    using namespace chart;
    const Scratch scratch;
    const auto path = scratch.path / "source.KAP";
    writePanel(path);
    const ResourceManager resources;
    BsbReaderCache cache(&resources);
    const auto bounds = projected(179.2, -0.1, 180.8, 0.1);
    constexpr unsigned tileEdge = 258;
    std::size_t unbufferedCharge{};
    std::vector<std::uint8_t> expectedTile;
    {
        auto plain = BsbChart::open(path, &resources);
        unbufferedCharge = resources.snapshot().cpuBytes;
        auto window = plain->readWindow(bounds, tileEdge, tileEdge);
        require(window.has_value(), "Unbuffered reader could not paint the fixture tile");
        expectedTile = std::move(window->raster.rgba);
    }
    std::vector<std::uint8_t> pixels;
    {
        const auto window = cache.readWindow(path, bounds, 60, 12);
        require(window && !window->raster.rgba.empty(), "Shared KAP reader did not produce a raster window");
        pixels = window->raster.rgba;
    }
    const auto cached = resources.snapshot().cpuBytes;
    require(cached > 0, "The completed request did not retain an accounted KAP reader");
    std::stop_source cancelled;
    cancelled.request_stop();
    require(!cache.readWindow(path, bounds, 60, 12, cancelled.get_token()),
        "A cancelled request resumed the retained KAP reader");
    {
        const auto window = cache.readWindow(path, bounds, 60, 12);
        require(window && window->raster.rgba == pixels, "Reusing a KAP reader changed the raster output");
    }
    require(resources.snapshot().cpuBytes == cached, "Repeated reads accumulated KAP reader reservations");
    require(cached > unbufferedCharge, "The pressure fixture did not retain optional KAP buffering");
    const auto budget = resources.snapshot().budget;
    const auto windowHeadroom = cached - unbufferedCharge + expectedTile.size() / 2;
    const auto withheld = resources.tryReserve(ResourceKind::decodedChart,
        budget.cpuBytes - budget.temporaryBytes - unbufferedCharge - windowHeadroom);
    require(withheld.has_value(), "Cannot create managed pressure for the buffered KAP reader");
    {
        const auto window = cache.readWindow(path, bounds, tileEdge, tileEdge);
        require(window && window->raster.rgba == expectedTile,
            "A buffered KAP reader could not fall back to an unbuffered read under pressure");
    }
    cache.clear();
    require(resources.snapshot().cpuBytes == withheld->bytes(),
        "Clearing the KAP reader cache leaked a memory reservation");
}

void testParallelFilter() {
    using namespace chart;
    const Scratch scratch;
    const auto path = scratch.path / "parallel.KAP";
    writePanel(path);
    const ResourceManager resources;
    WorkerPool pool(2, {}, WorkerPool::CountPolicy::headless);
    BsbReaderCache cache(&resources, &pool);
    // Cross a sharp palette change and two strip boundaries. Exercise
    // both reconstruction and reduction with an incomplete last strip.
    for (double span : {0.006, 0.025}) {
        const auto bounds = projected(180 - span, -span, 180 + span, span);
        const auto expected = BsbChart::open(path)->readWindow(bounds, 258, 129, {}, RasterScaling::detail);
        const auto read = [&] {
            const auto result = cache.readWindow(path, bounds, 258, 129, {}, RasterScaling::detail);
            return result && expected && result->raster.rgba == expected->raster.rgba;
        };
        require(read(), "Parallel filter changed pixels");
        // Both pool workers can own pages. Queued strips must be claimed
        // inline in this case rather than waiting on another loader.
        std::latch entered(2);
        const auto load = [&] {
            entered.arrive_and_wait();
            return read();
        };
        auto first = pool.submit(Priority::visibleChart, load);
        auto second = pool.submit(Priority::visibleChart, load);
        const bool a = first.get();
        const bool b = second.get();
        require(a && b, "Competing page filters changed pixels");
    }
    cache.clear();
    require(!resources.snapshot().cpuBytes, "Parallel strips leaked chart or temporary memory");
}

void testRasterTileDiskCache() {
    using namespace chart;
    const Scratch scratch;
    const ResourceManager resources;
    const auto generation = scratch.path / generationDirectory / std::string(64, 'a');
    fs::create_directories(generation);
    const RasterTileKey key{generation, 9, 2, 3};
    const Bounds interior{10, 20, 266, 276};
    const Bounds padded{9, 19, 267, 277};
    constexpr unsigned edge = 258;
    auto original = std::make_shared<ChartRasterTile>();
    original->bounds = interior;
    original->raster = {padded, edge, edge, std::vector<std::uint8_t>(edge * edge * 4, 133)};
    {
        RasterTileCache cache({});
        const auto put = [&](int x) {
            cache.remember({generation, 9, x, 3}, original);
        };
        const auto get = [&](int x) {
            return cache.lookup({generation, 9, x, 3}, interior, padded, edge, edge);
        };
        for (int x = 0; x < 100; ++x) put(x);
        require(get(0) == original && get(2) == original, "Raster lookup used an expired temporary digest");
        for (int x = 100; x < 202; ++x) put(x);
        require(get(3) && get(0), "Two adjacent harbour zooms exceeded the default tile budget");
        for (int x = 202; x < 270; ++x) put(x);
        require(get(0) == original && !get(1), "LRU splice or eviction invalidated the wrong raster key");
        auto replacement = std::make_shared<ChartRasterTile>();
        replacement->bounds = interior;
        replacement->raster = {padded, 1, 1, {1, 2, 3, 4}};
        cache.remember(key, replacement);
        require(cache.lookup(key, interior, padded, 1, 1) == replacement && !get(2),
                "Replacing a geometry under the same digest left a dangling index");
    }
    {
        const auto blocked = scratch.path / "blocked";
        std::ofstream(blocked) << "regular file";
        RasterTileCache cache(blocked);
        cache.remember(key, original);
        require(cache.flushWrites() && cache.lookup(key, interior, padded, edge, edge) == original,
                "A failed interactive write must keep the displayed tile available");
        require(!cache.lookup(key, interior, padded, edge, edge, {}, RasterPass::prepare),
                "A RAM-only tile was mistaken for a prepared disk tile");
        cache.remember(key, original, RasterPass::prepare);
        require(!cache.flushWrites(), "A failed headless tile write went unreported");
        fs::remove(blocked);
        cache.remember(key, original, RasterPass::prepare);
        require(cache.flushWrites() && cache.lookup(key, interior, padded, edge, edge, {}, RasterPass::prepare),
                "A failed headless write blocked a successful retry");
        fs::remove_all(blocked);
    }
    auto memory = resources.tryReserve(ResourceKind::decodedChart, original->raster.rgba.size());
    require(memory.has_value(), "Cannot reserve fixture tile pixels");
    original->memory = std::make_shared<ResourceReservation>(std::move(*memory));

    {
        RasterTileCache cache(scratch.path, &resources);
        require(!cache.lookup(key, interior, padded, edge, edge), "Empty raster cache contained a tile");
        cache.remember(key, original, RasterPass::readAhead);
        require(cache.lookup(key, interior, padded, edge, edge, {}, RasterPass::readAhead) == original &&
                cache.flushWrites() && !cache.lookup(key, interior, padded, edge, edge, {}, RasterPass::prepare),
                "Unused predictions should stay in RAM without creating a disk tile");
        require(cache.lookup(key, interior, padded, edge, edge) == original,
            "A completed tile did not become available in RAM");
        require(cache.flushWrites(), "Unexpected preparation failure during interactive caching");
    }
    {
        RasterTileCache fresh(scratch.path, &resources);
        const auto loaded = fresh.lookup(key, interior, padded, edge, edge);
        require(loaded && loaded != original && loaded->raster.rgba == original->raster.rgba &&
            loaded->memory && loaded->memory->bytes() >= loaded->raster.rgba.size(),
            "A fresh cache could not reopen a tile queued for background persistence");
        const RasterTileKey otherLevel{key.generation, 10, 2, 3};
        require(!fresh.lookup(otherLevel, interior, padded, edge, edge),
            "Disk tile from another zoom level was used");
    }
    std::vector<fs::path> stored;
    for (const auto& entry : fs::recursive_directory_iterator(scratch.path)) {
        if (entry.is_regular_file() && entry.path().extension() == ".tile") stored.push_back(entry.path());
    }
    require(stored.size() == 1, "An asynchronously written tile was not present on disk");
    {
        auto busyShard = std::make_unique<CacheLock>(stored.front().parent_path() / ".writer.lock", std::stop_token{});
        auto prune = std::async(std::launch::async, [&] { return pruneRasterTileCache(scratch.path, 0); });
        const auto readiness = prune.wait_for(std::chrono::seconds(1));
        busyShard.reset();
        require(prune.get().entries == 0 && readiness == std::future_status::ready && fs::is_regular_file(stored.front()),
            "Raster pruning waited on or removed tiles from an active writer shard");
    }
    fs::resize_file(stored.front(), fs::file_size(stored.front()) - 1);
    RasterTileCache corrupted(scratch.path, &resources);
    require(!corrupted.lookup(key, interior, padded, edge, edge), "A truncated tile cache entry was accepted");
    const auto chartSource = generation / "retained.KAP";
    std::ofstream(chartSource) << "installed source";
    const auto trimmed = trimChartCacheToBudget(scratch.path, 0);
    require(trimmed.removed.entries == 1 && !fs::exists(stored.front()) && fs::is_regular_file(chartSource),
        "The disk budget did not evict disposable raster tiles while retaining chart data");
    constexpr std::size_t diskLimit = 4'096;
    std::ofstream(chartSource, std::ios::binary) << std::string(diskLimit, 'K');
    const ResourceManager tightDisk({.diskBytes = diskLimit});
    {
        RasterTileCache constrained(scratch.path, &tightDisk);
        constrained.remember(key, original);
        require(constrained.flushWrites(), "Interactive writes failed the preparation status");
        require(constrained.lookup(key, interior, padded, edge, edge) == original &&
            fs::is_regular_file(stored.front()) && fs::file_size(chartSource) == diskLimit,
            "Protected chart data prevented a valid raster tile from being cached within the disk quota");
    }
    const auto tileBytes = fs::file_size(stored.front());
    require(tileBytes > 0 && tightDisk.snapshot().observedDiskBytes == diskLimit + tileBytes,
        "Disk usage reporting omitted the protected chart data or the disposable raster tile");
    const auto overLimit = trimChartCacheToBudget(scratch.path, tileBytes - 1);
    require(!overLimit.overBudget && overLimit.retainedBytes == diskLimit && overLimit.removed.bytes == tileBytes &&
        !fs::exists(stored.front()) && fs::file_size(chartSource) == diskLimit,
        "Quota trimming did not reclaim the over-limit raster tile and retain its protected source");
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

void testPeruPanelIdentities() {
    using namespace chart;
    const Scratch scratch;
    const auto cache = scratch.path / "cache";
    fs::create_directories(cache / "providers/peru/packages");
    const auto catalogue = openProviderCatalogue(ChartProvider::peru, cache, {}, false, {});
    const auto region = projected(179, -1, 181, 1);
    const ChartMeshRequest overview{ChartPageRequest{region, region, 8'000}, 64 * 1024};
    const auto panel = scratch.path / "fixture.KAP";
    const auto extra = scratch.path / "thumbnail";
    std::ofstream(extra) << "ignored";
    struct Collision { const char *number, *first, *second; };
    constexpr Collision collisions[]{
        {"101", "peru:4101-01", "peru:4101-08"}, {"301", "peru:4101-03", "peru:4101-11"},
        {"2101", "peru:4101-21", "peru:4101-22"}, {"2301", "peru:4101-23", "peru:5301-23"},
        {"2401", "peru:4101-24", "peru:5301-24"},
    };
    for (const auto& [number, first, second] : collisions) {
        const auto member = std::string(number) + ".KAP";
        writePanel(panel, "WGS 84", "Shared name", 179, {.number = number});
        for (const auto id : {first, second}) {
            auto cell = catalogue->at(id);
            cell.coverage = {{179, -1, 181, 1}}; // Synthetic fixture crosses the date line.
            const auto path = providerPackagePath(cache, cell);
            writePackage(path, {{member.c_str(), panel}, {"scanned.tif", extra}, {"thumb.png", extra}});
            InventoryStore store(cache / "chart-inventory.sqlite");
            const auto digest = encSourcesFingerprint({path}, {}, {}, cache);
            const auto chart = loadRasterGeneration(cell, path, digest, cache, store, {}, overview, false, 1,
                                                    nullptr, {});
            require(chart && chart->id() == id && chart->rasterPage && chart->rasterPage->hasPixels() &&
                    chart->rasterPage->tiles.empty() && residentBytes(*chart) <= overview.residentLimit &&
                    chart->rasterPage->publicationDate == "01/05/2022" && chart->rasterPage->terms == sehinavTermsUrl,
                    "The small river overview must retain chart pixels, identity and raw KAP edition date");
            const auto source = chart->generation->bundle() / "source";
            require(fs::is_regular_file(source / member) && !fs::exists(source / "scanned.tif") &&
                    !fs::exists(source / "thumb.png"), "Extract only chart members");
            fs::remove(path);
        }
    }
    const auto reopened = openProviderCatalogue(ChartProvider::peru, cache, {}, true, {});
    require(reopened->size() == 10, "Offline inventory merged colliding KAPs");
    InventoryStore store(cache / "chart-inventory.sqlite");
    for (const auto& [number, first, second] : collisions) {
        const auto a = store.active("installed", first);
        const auto b = store.active("installed", second);
        require(a && b && a->generationManifest != b->generationManifest &&
                reopened->at(first).installedOnly() && reopened->at(second).installedOnly(),
                "Identical KAP names and NU must not share a generation");
        for (const auto* active : {&*a, &*b}) {
            const auto chart = loadPublishedRaster(*active, cache, overview, false, 2, nullptr, {});
            require(chart && chart->id() == active->identity && chart->rasterPage->hasPixels(),
                    "Reopen both colliding panels after dropping the download aliases");
        }
    }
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
    RasterTileCache tileCache(cache, &resources);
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
    auto chart = loadRasterGeneration(cell, package, digest, cache, store, {}, request, false, 2, &resources, {},
                                      &tileCache);
    require(chart && chart->generation && chart->rasterPage && chart->encSource.path.empty() && chart->tiles.empty(),
        "A raster publication reported ENC features or lacked a raster page or lease");
    const auto& page = *chart->rasterPage;
    require(page.title == "Test sheet" && page.producer == cell.producer && page.edition == "2" &&
        page.revision == "3" && page.publicationDate == "01/05/2022" && !page.notice.empty() && !page.terms.empty(),
        "Raster publication dropped publisher or edition metadata");
    require(page.raster.rgba.empty() && !page.tiles.empty() && chart->meshPage &&
        chartMeshCovers(chart->bounds, chart->meshPage, region) && page.metresPerPixel > 0 &&
        page.requestedMetresPerPixel == 2'000,
        "Viewport preparation did not cover the view with reusable raster tiles");
    for (const auto& tile : page.tiles) {
        require(static_cast<bool>(tile), "Raster page contains an empty tile");
        const auto& raster = tile->raster;
        require(raster.width <= 258 && raster.height <= 258 && raster.bounds.contains(tile->bounds) &&
            raster.bounds.west < tile->bounds.west && raster.bounds.east > tile->bounds.east &&
            raster.rgba.size() == static_cast<std::size_t>(raster.width) * raster.height * 4 &&
            tile->memory && tile->memory->bytes() >= raster.rgba.size(),
            "Raster tiles were unbounded, unguarded or unaccounted");
    }
    require(pixel(page, mercator(179.11, 0.04), {220, 20, 30, 255}),
        "A partial inset cutline erased the opaque panel beneath it");
    require(pixel(page, mercator(-179.5, 0.04), {40, 230, 50, 255}),
        "A tile east of the antimeridian did not keep its chart colors");
    require(pixel(page, mercator(178.9, 0.04), {0, 0, 0, 0}),
        "An edge tile painted pixels beyond the exact chart cutline");
    const auto active = store.active("installed", cell.id());
    require(active && active->standard == "BSB/KAP" && active->polygons.size() == 2 &&
        active->cell.fingerprint != digest && datasetGenerationFingerprint(active->cell.fingerprint),
        "Raster generation did not publish exact panel coverage or immutable identity");
    require(fs::remove(package), "Could not remove downloaded package alias");
    const auto offlineCatalogue = openProviderCatalogue(ChartProvider::peru, cache, {}, true, {});
    require(offlineCatalogue->size() == 1 && offlineCatalogue->at(cell.id()).installedOnly() &&
        offlineCatalogue->at(cell.id()).coverage == active->cell.coverage,
        "Installed Peru coverage disappeared when its catalogue and archive alias were unavailable");

    ChartMeshRequest tightBudget = request;
    tightBudget.viewport->preferred = projected(178.5, -1.1, 181.5, 1.1);
    tightBudget.residentLimit = 4 * 258 * 258 * 4;
    const auto smallerPage = loadPublishedRaster(*active, cache, tightBudget, false, 3, &resources, {}, &tileCache);
    require(smallerPage && chartMeshCovers(smallerPage->bounds, smallerPage->meshPage, region) &&
        smallerPage->rasterPage->metresPerPixel == page.metresPerPixel &&
        smallerPage->rasterPage->tiles.size() <= 4 &&
        pixel(*smallerPage->rasterPage, mercator(179.11, 0.04), {220, 20, 30, 255}) &&
        pixel(*smallerPage->rasterPage, mercator(-179.5, 0.04), {40, 230, 50, 255}),
        "Raster paging lost visible coverage or downsampled the grid to retain speculative margins");
    tightBudget.residentLimit = 5'000;
    const auto tinyPage = loadPublishedRaster(*active, cache, tightBudget, false, 3, &resources, {}, &tileCache);
    require(tinyPage && tinyPage->rasterPage && tinyPage->rasterPage->tiles.empty() &&
        !tinyPage->rasterPage->raster.rgba.empty() && residentBytes(*tinyPage) <= tightBudget.residentLimit &&
        chartMeshCovers(tinyPage->bounds, tinyPage->meshPage, region) &&
        pixel(*tinyPage->rasterPage, mercator(179.3, 0.04), {220, 20, 30, 255}) &&
        pixel(*tinyPage->rasterPage, mercator(-179.5, 0.04), {40, 230, 50, 255}),
        "A sub-tile resident budget did not keep usable raster coverage within budget");

    auto published = loadPublishedRaster(*active, cache, request, false, 3, &resources, {}, &tileCache);
    require(published && published->portrayalRevision == 3 &&
        sameTiles(page, *published->rasterPage),
        "An offline reopen depended on the downloaded alias or rebuilt resident tiles");

    const auto margin = projected(178.5, -1.1, 181.5, 1.1);
    const ChartMeshRequest withVectorMargin{ChartPageRequest{margin, margin, 2'000, region}};
    const auto visibleRaster = loadPublishedRaster(*active, cache, withVectorMargin, false, 3, &resources, {}, &tileCache);
    require(visibleRaster && sameTiles(page, *visibleRaster->rasterPage),
        "Raster preparation rendered the vector symbol margin before the visible tiles");

    const auto panned = projected(179.12, -0.08, 180.88, 0.08);
    const ChartMeshRequest panRequest{ChartPageRequest{panned, panned, 2'000}};
    auto shifted = loadPublishedRaster(*active, cache, panRequest, false, 3, &resources, {}, &tileCache);
    require(shifted && sameTiles(page, *shifted->rasterPage),
        "A small pan or a change in the framebuffer pixel phase invalidated reusable chart tiles");

    const auto alternateWorld = projected(-180.9, -0.1, -179.1, 0.1);
    const ChartMeshRequest wrapRequest{ChartPageRequest{alternateWorld, alternateWorld, 2'000}};
    auto wrapped = loadPublishedRaster(*active, cache, wrapRequest, false, 3, &resources, {}, &tileCache);
    require(wrapped && sameTiles(page, *wrapped->rasterPage),
        "An equivalent world copy issued a different tile request");

    const auto detail = projected(179.6, -0.05, 180.4, 0.05);
    const ChartMeshRequest zoomRequest{ChartPageRequest{detail, detail, 1'000}};
    auto finer = loadPublishedRaster(*active, cache, zoomRequest, false, 3, &resources, {}, &tileCache);
    require(finer && !finer->rasterPage->tiles.empty() && finer->rasterPage->metresPerPixel < page.metresPerPixel,
        "Zooming in did not select a finer cached tile level");
    auto zoomedOut = loadPublishedRaster(*active, cache, request, false, 3, &resources, {}, &tileCache);
    require(zoomedOut && sameTiles(page, *zoomedOut->rasterPage),
        "Returning to the first zoom level rebuilt its tiles");

    const auto floor = page.minimumProjectedMetresPerPixel;
    const auto focus = mercator(179.65, 0.4);
    const Bounds overzoom{focus.x - 10, focus.y - 10, focus.x + 10, focus.y + 10};
    const auto overzoomed = loadPublishedRaster(*active, cache, {ChartPageRequest{overzoom, overzoom, 1}},
                                                false, 3, &resources, {}, &tileCache);
    const auto closer = loadPublishedRaster(*active, cache, {ChartPageRequest{overzoom, overzoom, 0.1}},
                                            false, 3, &resources, {}, &tileCache);
    require(floor > 1 && overzoomed && closer && !overzoomed->rasterPage->tiles.empty() &&
        overzoomed->rasterPage->metresPerPixel > 1 && sameTiles(*overzoomed->rasterPage, *closer->rasterPage) &&
        sameRasterScale(1, 0.1, floor), "Overzooming rebuilt raster tiles finer than the source chart can resolve");

    {
        ChartMeshRequest filtered{ChartPageRequest{overzoom, overzoom, 1}};
        filtered.rasterScaling = RasterScaling::smooth;
        const auto read = [&] {
            return loadPublishedRaster(*active, cache, filtered, false, 3, &resources, {}, &tileCache);
        };
        auto first = read();
        require(first && sameTiles(*overzoomed->rasterPage, *first->rasterPage) &&
                first->rasterPage->filteredTiles.size() == first->rasterPage->tiles.size() &&
                first->rasterPage->filteredTiles.front()->filtered,
                "Optional scaling discarded original tiles or changed the grid");
        filtered.viewport->metresPerPixel = 0.1;
        const auto repeat = read();
        require(repeat && repeat->rasterPage->filteredTiles == first->rasterPage->filteredTiles,
                "Filtered overzoom lost resident tiles");
        filtered.rasterScaling = RasterScaling::detail;
        const auto enhanced = read();
        require(enhanced && enhanced->rasterPage->tiles == first->rasterPage->tiles &&
                enhanced->rasterPage->filteredTiles.size() == first->rasterPage->filteredTiles.size() &&
                enhanced->rasterPage->filteredTiles != first->rasterPage->filteredTiles,
                "Detail cache key collided with smooth or displaced the originals");
        require(overzoomed->rasterPage->filteredTiles == enhanced->rasterPage->filteredTiles &&
                closer->rasterPage->filteredTiles == enhanced->rasterPage->filteredTiles,
                "Default raster requests did not reuse the detail tiles");
        filtered.rasterScaling = RasterScaling::original;
        const auto unfiltered = read();
        require(unfiltered && unfiltered->rasterPage->filteredTiles.empty() &&
                unfiltered->rasterPage->tiles == enhanced->rasterPage->tiles,
                "Original mode did not select the unfiltered tiles alone");
        // A small budget can switch both requests to a single fallback image.
        filtered.residentLimit = residentBytes(*unfiltered) + 1024;
        const auto original = read();
        filtered.rasterScaling = RasterScaling::detail;
        const auto pressured = read();
        require(pressured && original && pressured->rasterPage->filteredTiles.empty() &&
                pressured->rasterPage->hasPixels() && pressured->rasterPage->metresPerPixel == original->rasterPage->metresPerPixel &&
                pressured->rasterPage->tiles == original->rasterPage->tiles &&
                pressured->rasterPage->raster.rgba == original->rasterPage->raster.rgba,
                "Optional refinement displaced the original under pressure");
    }

    // Both pans have the same viewport and zoom. At the ideal level, the
    // second pan exposes a third column and exceeds the four-tile budget.
    constexpr double panScale = 100;
    const auto probe = projected(179.65, 0.4, 179.66, 0.41);
    const auto sample = loadPublishedRaster(*active, cache, {ChartPageRequest{probe, probe, panScale}},
                                            false, 3, &resources, {}, &tileCache);
    require(sample && !sample->rasterPage->tiles.empty(), "Cannot find the raster grid at the test zoom");
    const double span = sample->rasterPage->tiles.front()->bounds.east - sample->rasterPage->tiles.front()->bounds.west;
    const auto edge = [&](double coordinate) {
        return std::round((coordinate + 0.5 * worldWidth) / span) * span - 0.5 * worldWidth;
    };
    const auto panCentre = Point{edge(probe.west), edge(probe.south)};
    const auto renderPan = [&](double x) {
        const Bounds window{x - 0.75 * span, panCentre.y - 0.25 * span,
                            x + 0.75 * span, panCentre.y + 0.25 * span};
        const ChartMeshRequest pan{ChartPageRequest{window, window, panScale}, 4 * (258 * 258 * 4 + 1024)};
        return loadPublishedRaster(*active, cache, pan, false, 3, &resources, {}, &tileCache);
    };
    const auto left = renderPan(panCentre.x);
    const auto right = renderPan(panCentre.x + 0.5 * span);
    require(left && right && !left->rasterPage->tiles.empty() && !right->rasterPage->tiles.empty() &&
        left->rasterPage->metresPerPixel == right->rasterPage->metresPerPixel,
        "Panning at a fixed zoom changed the raster sampling level at a tile boundary");

    require(!fs::exists(published->generation->bundle() / "raster-window.cache"),
        "Tiled rendering rewrote the legacy viewport-specific cache");
    ChartMeshRequest metadataOnly;
    metadataOnly.metadataOnly = true;
    auto metadata = loadPublishedRaster(*active, cache, metadataOnly, false, 3, &resources, {}, &tileCache);
    require(metadata && metadata->rasterPage && metadata->rasterPage->tiles.empty() &&
        metadata->rasterPage->producer == cell.producer, "Metadata-only reopen decoded pixels or lost raster status");

    writePackage(package, {{"../outside.KAP", panel}});
    requireError<std::runtime_error>([&] { validateRasterPackage(package, {}, &resources); },
        "Raster transfer validation accepted traversal in an exchange set");
    const auto broken = scratch.path / "broken.KAP";
    std::ofstream(broken) << "not a chart";
    writePackage(package, {{"edition-3/base.KAP", broken}});
    const auto invalidDigest = encSourcesFingerprint({package}, {}, {}, cache);
    requireError<std::runtime_error>([&] {
        (void)loadRasterGeneration(cell, package, invalidDigest, cache, store, active, request, false, 3, &resources,
                                   {}, &tileCache);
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
            active->cell.edition == "2" && active->cell.update == "3" && active->cell.issueDate == "01/05/2022" &&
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
    // Prepare the same projected grid as the viewer. A new loader only
    // returns enhancements in the preview pass when all are on disk.
    const auto close = projected(179.95, -0.04, 180.05, 0.04);
    auto prepare = sources;
    prepare.meshRequest = {ChartPageRequest{close, close, 12}};
    prepare.meshRequest.rasterPass = RasterPass::preview;
    const auto load = [&] {
        std::shared_ptr<const ChartRasterPage> page;
        streamCharts(prepare, [&](Chart chart) { page = chart.rasterPage; });
        require(page && !page->tiles.empty(), "Missing original during KAP preparation");
        return page;
    };
    const auto preview = load();
    require(preview->filteredTiles.empty(), "A cold preview performed filtering");
    const auto tileCount = [&] {
        std::size_t count = 0;
        for (const auto& entry : fs::recursive_directory_iterator(cache / rasterTileCacheDirectory)) {
            if (entry.is_regular_file() && entry.path().extension() == ".tile") ++count;
        }
        return count;
    };
    auto zoom = prepare.meshRequest;
    zoom.rasterPass = RasterPass::zoomPreview;
    const auto zoomed = loadPublishedRaster(*updated, cache, zoom, false, 0, &resources, {});
    const auto nativePreview = zoomed ? zoomed->rasterPage : nullptr;
    require(nativePreview && nativePreview->metresPerPixel < preview->metresPerPixel &&
            nativePreview->filteredTiles.empty(), "Zooming in should show originals without a coarser preview");
    const auto initialTiles = tileCount();
    prepare.meshRequest.metadataOnly = true;
    prepare.meshRequest.rasterPass = RasterPass::prepare;
    const auto built = load();
    require(built->filteredTiles.size() == built->tiles.size(), "Headless preparation skipped KAP tiles");
    require(built->metresPerPixel == nativePreview->metresPerPixel && built->tiles.size() == nativePreview->tiles.size(),
            "Zoom preview and refinement chose different grids");
    require(tileCount() > initialTiles + built->tiles.size() + built->filteredTiles.size(),
            "Preparation failed to persist a reduced level beyond the cold preview");
    prepare.meshRequest.metadataOnly = false;
    prepare.meshRequest.rasterPass = RasterPass::preview;
    const auto cached = load();
    require(preview->tiles.size() < built->tiles.size() &&
            preview->metresPerPixel > built->metresPerPixel,
            "A cold preview decoded the full viewport before presenting an overview");
    require(cached->filteredTiles.size() == built->filteredTiles.size(), "Missing filtered disk tiles after ingest");
    for (std::size_t i = 0; i < cached->tiles.size(); ++i) {
        require(!cached->tiles[i]->filtered && cached->filteredTiles[i]->filtered &&
                cached->tiles[i]->raster.rgba == built->tiles[i]->raster.rgba &&
                cached->filteredTiles[i]->raster.rgba == built->filteredTiles[i]->raster.rgba,
                "Reopening a prepared page changed pixels or the shader selection");
    }
    prepare.meshRequest.rasterScaling = RasterScaling::smooth;
    require(load()->filteredTiles.empty(), "A different scaling mode reused the detail cache");
    prepare.meshRequest.rasterScaling = RasterScaling::original;
    require(load()->filteredTiles.empty(), "Original mode displayed prepared enhancements");

    // A neighbouring view uses the installed generation without returning a
    // page to the viewer. Its filtered pixels must be ready on the next preview.
    {
        WorkerPool pool(1);
        ChartLoader loader(pool);
        const auto next = projected(179.82, -0.04, 179.92, 0.04);
        prepare.meshRequest.rasterScaling = RasterScaling::detail;
        prepare.meshRequest.viewport = ChartPageRequest{next, next, 12, next};
        std::shared_ptr<const ChartRasterPage> last;
        const auto read = [&](Chart chart) { last = chart.rasterPage; };
        loader.stream(prepare, read, {}, {});
        require(last && last->filteredTiles.empty(), "A new strip should have no prepared enhancements");
        std::stop_source cancelled;
        cancelled.request_stop();
        loader.warmRasterTiles(prepare.remoteCells, prepare.meshRequest, cancelled.get_token());
        loader.stream(prepare, read, {}, {});
        require(last && last->filteredTiles.empty(), "A cancelled prediction still prepared tiles");
        loader.warmRasterTiles(prepare.remoteCells, prepare.meshRequest, {});
        last.reset();
        loader.stream(prepare, read, {}, {});
        require(last && !last->tiles.empty() && last->filteredTiles.size() == last->tiles.size(),
                "Installed raster read-ahead did not prime the next preview");
    }

    std::vector<Chart> charts;
    streamCharts(sources, [&](Chart chart) { charts.push_back(std::move(chart)); });
    require(charts.size() == 1 && charts.front().rasterPage && !charts.front().rasterPage->tiles.empty() &&
            charts.front().rasterPage->publicationDate == "01/05/2022" &&
            charts.front().rasterPage->notice == "2025-43 | 06/02/2025",
        "The normal offline viewer needed the imported source folder or a publisher catalog to open the chart");

    charts.clear();
    sources.offline = false;
    sources.catalogueRefresh.manualSince = refreshNow();
    sources.providerCatalogue = openProviderCatalogue(ChartProvider::brasil, cache, sources.catalogueRefresh, false, {});
    require(sources.providerCatalogue->at("brasil:1501").installedOnly() &&
            sources.providerCatalogue->at("brasil:1712").snapshotOnly(),
        "Manual refresh lost the local edition or hid other Brazil sheets available in the snapshot");
    streamCharts(sources, [&](Chart chart) { charts.push_back(std::move(chart)); });
    require(charts.size() == 1 && charts.front().rasterPage && !charts.front().rasterPage->tiles.empty(),
        "Normal online loading could not use an installed-only raster without downloading it");
}

void testCachedBrazilArchive() {
    using namespace chart;
    const Scratch scratch;
    const auto panel = scratch.path / "fixture.KAP";
    writePanel(panel);
    const auto cache = scratch.path / "cache";
    const auto packages = cache / "providers/brasil/packages";
    fs::create_directories(packages);
    writePackage(packages / "999999.zip", {{"local.KAP", panel}});
    ChartSources sources;
    sources.enableNoaa = false;
    sources.providers = {ChartProvider::brasil};
    sources.cacheDirectory = cache;
    sources.remoteCells = {"brasil:999999"};
    sources.refresh = true;
    sources.meshRequest.metadataOnly = true;
    bool loaded = false;
    streamCharts(sources, [&](Chart chart) { loaded = chart.id() == "brasil:999999" && chart.rasterPage; });
    require(loaded && !fs::exists(brazilRasterSnapshotPath(cache)),
            "Manual refresh must open an unmapped local ZIP by ID without downloading anything");
    const auto installed = openProviderCatalogue(ChartProvider::brasil, cache, {}, true, {});
    const auto& cell = installed->at("brasil:999999");
    require(cell.installedOnly() && !cell.coverage.empty(), "Published KAP coverage must override the archive hint");
}

void testBrazilSnapshotBlocks() {
    using namespace chart;
    const Scratch scratch;
    const auto& cache = scratch.path;
    const auto archive = brazilRasterSnapshotPath(cache);
    const auto directory = brazilRasterBlockDirectory(cache);
    fs::create_directories(directory);
    // Santos 1711 crosses a block boundary. Both adjoining sheets are
    // entirely inside the second block. Presence is only a scheduling hint.
    const auto second = directory / "57226820.xz-block";
    std::ofstream(second).put('x');
    fs::resize_file(second, 10'416'724);
    const auto partial = openProviderCatalogue(ChartProvider::brasil, cache, {}, true, {});
    require(!partial->contains("brasil:1711") && partial->contains("brasil:1712") &&
            partial->contains("brasil:1713") && !hasCachedBrazilRasterSnapshot(cache),
            "Brazil block availability must follow the exact sheet members");
    const auto first = directory / "45989368.xz-block";
    std::ofstream(first).put('x');
    fs::resize_file(first, 11'237'452);
    const auto complete = openProviderCatalogue(ChartProvider::brasil, cache, {}, true, {});
    require(complete->at("brasil:1711").inventoryCell(cache).cachedParts && !complete->contains("brasil:unknown"),
            "Brazil block discovery did not require every part of a real sheet");
    try {
        (void)extractBrazilRasterSnapshotSheet(cache, cache / "sheet", "1711", nullptr, {}, true);
        throw std::logic_error("An unverified Brazil block reached extraction");
    } catch (const std::runtime_error& error) {
        require(std::string_view(error.what()).find("SHA-256") != std::string_view::npos,
                "The offline reader must check the block digest before decoding");
    }
    require(!fs::exists(archive), "Offline extraction attempted to replace the full archive");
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
    const ResourceManager limited({.cpuBytes = 64ULL << 20, .temporaryBytes = 24ULL << 20});
    extractBrazilRasterSnapshot(package, extracted, {}, &limited);
    const auto sheets = discoverBrazilRasterSheets(extracted);
    require(sheets.size() == 1 && sheets.front().chartNumber == "1501" && sheets.front().files.size() == 3 &&
            !fs::exists(extracted / "manual.pdf"), "Snapshot extraction did not preserve just the raster inputs");

    const auto zip = scratch.path / "wrong-format.zip";
    writePackage(zip, {{"150101.kap", source / "150101.kap"}});
    requireError<std::runtime_error>([&] { extractBrazilRasterSnapshot(zip, scratch.path / "bad"); },
                                     "Brazil snapshot input accepted an unsupported container");

    const auto truncated = scratch.path / "truncated.tar.xz";
    fs::copy_file(package, truncated);
    fs::resize_file(truncated, fs::file_size(truncated) - 1);
    requireError<std::runtime_error>([&] { extractBrazilRasterSnapshot(truncated, scratch.path / "incomplete"); },
                                     "Brazil snapshot input accepted an incomplete XZ footer");

    const ResourceManager noDisk({.diskBytes = 1});
    requireError<ResourcePressure>([&] { extractBrazilRasterSnapshot(package, scratch.path / "low-disk", {}, &noDisk); },
                                   "Brazil snapshot extraction exceeded the staging disk budget");
}

} // namespace

int main(int argc, char** argv) try {
    if (argc == 3 && std::string_view(argv[1]) == "--write-brazil-fixture") {
        writeBrazilSheet(argv[2], {});
        return 0;
    }
    require(argc == 1, "Usage: bsb-chart-tests [--write-brazil-fixture DIRECTORY]");

    testBsbWindow();
    testFractionalFootprints();
    testFilterKernel();
    testBsbReaderReuse();
    testParallelFilter();
    testRasterTileDiskCache();
    testRasterGeneration();
    testPeruPanelIdentities();
    testBrazilRasterImport();
    testCachedBrazilArchive();
    testBrazilSnapshotBlocks();
    testBrazilSnapshotInput();
    return 0;
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
