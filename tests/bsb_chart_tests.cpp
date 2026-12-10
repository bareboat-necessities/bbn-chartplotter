/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "raster/bsb_chart.hpp"

#include <cstdlib>
#include <fstream>
#include <iostream>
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

// An indexed 128 MiB sheet (raw) in two colors. The narrower chart polygon
// crosses the date line and clips the uncharted printed border.
void writePanel(const fs::path& path, std::string_view datum = "WGS 84") {
    constexpr unsigned rows = 8192;
    std::ofstream output(path, std::ios::binary);
    output <<
        "VER/3.0\r\n"
        "BSB/NA=Fixture chart,NU=42,RA=16384,8192,DU=200\r\n"
        "KNP/SC=10000,GD=" << datum << ",PR=MERCATOR,PP=0.0\r\n"
        "    UN=METRES,SD=Test water reference\r\n"
        "CED/SE=2,RE=3,ED=01/05/2022\r\n"
        "NTM/NE=2025-42,ND=05/26/2025\r\n"
        "OST/1\r\n"
        "IFM/2\r\n"
        "RGB/1,220,20,30\r\n"
        "RGB/2,40,230,50\r\n"
        "REF/1,0,0,2,178\r\n"
        "REF/2,16384,0,2,-178\r\n"
        "REF/3,0,8192,-2,178\r\n"
        "REF/4,16384,8192,-2,-178\r\n"
        "PLY/1,1,179\r\nPLY/2,1,-179\r\nPLY/3,-1,-179\r\nPLY/4,-1,179\r\n";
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

    const auto unknown = scratch.path / "unknown.KAP";
    writePanel(unknown, "CORREGO ALEGRE");
    requireError<std::runtime_error>([&] { (void)chart::BsbChart::open(unknown); },
                                     "Unsupported datum was treated as WGS84");
}

} // namespace

int main() try {
    testBsbWindow();
    return 0;
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
