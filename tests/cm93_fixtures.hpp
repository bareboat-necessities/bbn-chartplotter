/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "legacy_cm93v2/cell_reader.hpp"

#include <bit>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <numbers>
#include <string>
#include <string_view>
#include <vector>

// Writes small CM93 cells and dictionaries, so that the tests need no
// commercial data. The class and attribute numbers are made up.
namespace chart::cm93_fixture {

using Bytes = std::vector<std::uint8_t>;

template<class T>
void put(Bytes& output, T value) {
    if constexpr (std::is_same_v<T, double>) put(output, std::bit_cast<std::uint64_t>(value));
    else if constexpr (std::is_same_v<T, float>) put(output, std::bit_cast<std::uint32_t>(value));
    else for (std::size_t i = 0; i < sizeof(T); ++i) output.push_back(static_cast<std::uint8_t>(value >> 8 * i));
}

// The attribute values of an object.
struct Values {
    Bytes bytes;
    std::uint8_t count{};

    Values& byte(std::uint8_t attribute, std::uint8_t value) { return start(attribute).append(value); }
    Values& tenths(std::uint8_t attribute, std::uint16_t value) { return start(attribute).append(value); }
    Values& integer(std::uint8_t attribute, std::uint32_t value) { return start(attribute).append(value); }
    Values& real(std::uint8_t attribute, float value) { return start(attribute).append(value); }
    Values& text(std::uint8_t attribute, std::string_view value, bool prefixed = false) {
        start(attribute);
        bytes.insert(bytes.end(), prefixed ? 3 : 0, 1);
        bytes.insert(bytes.end(), value.begin(), value.end());
        return append(std::uint8_t{});
    }
    Values& list(std::uint8_t attribute, std::initializer_list<std::uint8_t> codes) {
        start(attribute).append(static_cast<std::uint8_t>(codes.size()));
        bytes.insert(bytes.end(), codes);
        return *this;
    }

private:
    Values& start(std::uint8_t attribute) {
        ++count;
        return append(attribute);
    }
    template<class T>
    Values& append(T value) {
        put(bytes, value);
        return *this;
    }
};

constexpr std::uint16_t reversed = 0x8000;

struct CellWriter {
    double west{}, south{}, east{}, north{}; // Degrees. The east can exceed 180.
    std::vector<std::vector<cm93::GridPoint>> edges;
    struct Sounding { std::uint16_t x, y, value; };
    std::vector<std::vector<Sounding>> soundings;
    std::vector<cm93::GridPoint> points;
    std::uint16_t objects{};
    Bytes objectBytes;

    // Shape 1 is a point, 2 a line, 4 an area, 8 a group of soundings and 0 none.
    std::uint16_t object(std::uint8_t number, unsigned shape, const std::vector<std::uint16_t>& elements,
                         const Values& values = {}, const std::vector<std::uint16_t>& children = {}, int parent = -1) {
        Bytes body;
        if (shape == 2 || shape == 4) put(body, static_cast<std::uint16_t>(elements.size()));
        for (const auto element : elements) put(body, element);
        if (!children.empty()) {
            shape |= 0x10;
            put(body, static_cast<std::uint8_t>(children.size()));
            for (const auto child : children) put(body, child);
        }
        if (parent >= 0) {
            shape |= 0x20;
            put(body, static_cast<std::uint16_t>(parent));
        }
        if (values.count) {
            shape |= 0x80;
            put(body, values.count);
            body.insert(body.end(), values.bytes.begin(), values.bytes.end());
        }
        put(objectBytes, number);
        put(objectBytes, static_cast<std::uint8_t>(shape));
        put(objectBytes, static_cast<std::uint16_t>(body.size() + 4));
        objectBytes.insert(objectBytes.end(), body.begin(), body.end());
        return objects++;
    }

    [[nodiscard]] Bytes plain() const {
        Bytes tables;
        std::uint32_t edgePoints{}, soundingPoints{};
        for (const auto& edge : edges) {
            put(tables, static_cast<std::uint16_t>(edge.size()));
            for (const auto [x, y] : edge) {
                put(tables, x);
                put(tables, y);
            }
            edgePoints += static_cast<std::uint32_t>(edge.size());
        }
        for (const auto& group : soundings) {
            put(tables, static_cast<std::uint16_t>(group.size()));
            for (const auto [x, y, value] : group) {
                put(tables, x);
                put(tables, y);
                put(tables, value);
            }
            soundingPoints += static_cast<std::uint32_t>(group.size());
        }
        for (const auto [x, y] : points) {
            put(tables, x);
            put(tables, y);
        }

        constexpr std::uint16_t head = 138;
        Bytes file;
        put(file, head);
        put(file, static_cast<std::uint32_t>(tables.size()));
        put(file, static_cast<std::uint32_t>(objectBytes.size()));
        for (const auto value : {west, south, east, north}) put(file, value);
        for (const auto value : {easting(west), northing(south), easting(east), northing(north)}) put(file, value);
        put(file, static_cast<std::uint16_t>(edges.size()));
        put(file, edgePoints);
        put(file, std::uint64_t{});
        put(file, static_cast<std::uint16_t>(soundings.size()));
        put(file, soundingPoints);
        put(file, std::uint32_t{});
        put(file, static_cast<std::uint16_t>(points.size()));
        put(file, std::uint32_t{});
        put(file, objects);
        file.resize(head);
        file.insert(file.end(), tables.begin(), tables.end());
        file.insert(file.end(), objectBytes.begin(), objectBytes.end());
        return file;
    }

    [[nodiscard]] Bytes encoded() const {
        auto file = plain();
        cm93::encodeBytes(file);
        return file;
    }

private:
    static constexpr double radius = 6'378'388.0, degree = std::numbers::pi / 180;
    static double easting(double longitude) { return longitude * degree * radius; }
    static double northing(double latitude) {
        return std::log(std::tan(std::numbers::pi / 4 + latitude * degree / 2)) * radius;
    }
};

enum Class : std::uint8_t {
    coverage = 1, land, intertidal, depthArea, coastline, zeroContour, contour, soundingGroup, lateralBuoy,
    light, wreck, note, church, trafficLine, unlisted, waterwayMark, obstruction, annotation, unknownClass,
    soundingDatum, generalBuoy, generalBeacon, navigationAid, tower, chartLine, specialBuoy, cardinalBuoy, installationBuoy,
    topmark,
};

enum Attribute : std::uint8_t {
    objectName = 1, information, minimumDepth, maximumDepth, contourDepth, markColour, lateralCategory, buoyShape,
    colour, lightCharacter, period, soundedDepth, wreckCategory, recordDate, noteText, soundingQuality, range, height,
    positionQuality, periodStart, markDescription, offsetEast, offsetNorth, annotationText, verticalDatum,
    towerCategory, lineCode, specialPurpose, landmarkFunction,
};

inline constexpr std::string_view classes =
    "; name|number|geometry\r\n_m_sor|1|A\r\nLNDARE|2|A\r\nITDARE|3|A\r\nDEPARE|4|A\r\nCOALNE|5|L\r\n"
    "ZEMCNT|6|L\r\nDEPCNT|7|L\r\nSOUNDG|8|P\r\nBOYLAT|9|P\r\nLIGHTS|10|P\r\nWRECKS|11|P\r\n_texto|12|P\r\n"
    "BUIREL|13|P\r\nTRFLNE|14|L\r\n_slgto|16|P\r\nOBSTRN|17|P\r\n"
    "ANNOTA|18|P\r\n_extra|19|P\r\nM_SDAT|20|A\r\n_boygn|21|P\r\n_bcngn|22|P\r\nGENNAV|23|P\r\nTOWERS|24|P\r\n"
    "_cmapl|25|L\r\nBOYSPP|26|P\r\nBOYCAR|27|P\r\nBOYINB|28|P\r\nTOPMAR|29|P\r\n";

inline constexpr std::string_view attributes =
    "OBJNAM|1|0|0|0|aSTRING\r\nINFORM|2|0|0|0|aCMPLX\r\nDRVAL1|3|0|0|0|aFLOAT\r\nDRVAL2|4|0|0|0|aFLOAT\r\n"
    "VALDCO|5|0|0|0|aFLOAT\r\nCOLMAR|6|0|0|0|aBYTE\r\nCATLAM|7|0|0|0|aBYTE\r\nBOYSHP|8|0|0|0|aBYTE\r\n"
    "COLOUR|9|0|0|0|aLIST\r\nLITCHR|10|0|0|0|aBYTE\r\nSIGPER|11|0|0|0|aFLOAT\r\nVALSOU|12|0|0|0|aFLOAT\r\n"
    "CATWRK|13|0|0|0|aBYTE\r\nRECDAT|14|0|0|0|aLONG\r\n_texta|15|0|0|0|aSTRING\r\nQUASOU|16|0|0|0|aLIST\r\n"
    "VALNMR|17|0|0|0|aFLOAT\r\nHEIGHT|18|0|0|0|aWORD10\r\nQUAPOS|19|0|0|0|aBYTE\r\nPERSTA|20|0|0|0|aLONG\r\n"
    "_slgta|21|0|0|0|aSTRING\r\n_wgsox|22|0|0|0|aFLOAT\r\n_wgsoy|23|0|0|0|aFLOAT\r\nANTXT1|24|0|0|0|aSTRING\r\n"
    "VERDAT|25|0|0|0|aBYTE\r\nCATTOW|26|0|0|0|aBYTE\r\n_lcode|27|0|0|0|aBYTE\r\nCATSPM|28|0|0|0|aLIST\r\n"
    "FUNCTN|29|0|0|0|aLIST\r\n";

// Land in the west, then an intertidal strip, shallow water and deep water
// with an island. The regions share their edges. The offsets are metres.
inline CellWriter coast(double west, double south, double size, float east = 0, float north = 0) {
    CellWriter cell{west, south, west + size, south + size, {}, {}, {}, 0, {}};
    constexpr std::uint16_t top = 65535;
    constexpr std::uint16_t boundary[]{0, 20000, 22000, 35000, top};
    // Edges 0 to 4 are the north-south lines.
    for (const auto x : boundary) {
        auto& line = cell.edges.emplace_back();
        const bool straight = x == 0 || x == top;
        for (unsigned step = 0; step <= 16; ++step) {
            const auto y = static_cast<std::uint16_t>(step == 16 ? top : step * 4096);
            const auto bend = straight || step == 0 || step == 16 ? 0 : static_cast<int>(700 * std::sin(step));
            line.push_back({static_cast<std::uint16_t>(x + bend), y});
        }
    }
    // Edges 5 to 8 are the southern and 9 to 12 the northern sides.
    for (const std::uint16_t y : {std::uint16_t{}, top}) {
        for (std::size_t i = 0; i < 4; ++i) cell.edges.push_back({{boundary[i], y}, {boundary[i + 1], y}});
    }
    cell.edges.push_back({{50000, 40000}, {53000, 40000}, {53000, 44000}, {50000, 43000}, {50000, 40000}});
    cell.edges.push_back({{40000, 10000}, {60000, 20000}});
    const auto region = [](std::uint16_t i) {
        return std::vector<std::uint16_t>{static_cast<std::uint16_t>(5 + i), static_cast<std::uint16_t>(1 + i),
            static_cast<std::uint16_t>((9 + i) | reversed), static_cast<std::uint16_t>(i | reversed)};
    };
    cell.object(coverage, 4, {5, 6, 7, 8, 4, 12 | reversed, 11 | reversed, 10 | reversed, 9 | reversed, 0 | reversed},
                Values{}.integer(recordDate, 20050412).real(offsetEast, east).real(offsetNorth, north));
    cell.object(land, 4, region(0), Values{}.text(objectName, "Testland "));
    cell.object(intertidal, 4, region(1));
    cell.object(depthArea, 4, region(2), Values{}.real(minimumDepth, 0).real(maximumDepth, 5));
    auto deep = region(3);
    deep.push_back(13);
    cell.object(depthArea, 4, deep, Values{}.real(minimumDepth, 5).real(maximumDepth, 30.3F));
    cell.object(land, 4, {13}, Values{}.text(objectName, "\xcele aux Tests")); // Windows-1252.
    cell.object(coastline, 2, {1}, Values{}.byte(positionQuality, 4));
    cell.object(zeroContour, 2, {2});
    cell.object(contour, 2, {3}, Values{}.real(contourDepth, 5));

    cell.soundings = {{{27000, 9000, 21}, {28000, 30000, 33}, {29000, 52000, 45}},
                      {{41000, 30000, 128}, {45000, 55000, 176}, {61000, 50000, 12040}}};
    cell.object(soundingGroup, 8, {0}, Values{}.list(soundingQuality, {1, 9}));
    cell.object(soundingGroup, 8, {1});

    cell.points = {{38000, 20000}, {43000, 47000}, {30000, 60000}, {10000, 30000}, {46000, 18000}, {47000, 30000}};
    const auto next = static_cast<std::uint16_t>(cell.objects + 1);
    const auto buoy = cell.object(lateralBuoy, 1, {0}, Values{}.byte(lateralCategory, 1).byte(buoyShape, 2)
        .byte(markColour, 3).text(information, "Buoy One", true).integer(periodStart, 501), {next});
    cell.object(light, 1, {0}, Values{}.list(colour, {4}).byte(lightCharacter, 2).real(period, 3).real(range, 4.5F)
        .tenths(height, 35), {}, buoy);
    cell.object(wreck, 1, {1}, Values{}.byte(wreckCategory, 2).real(soundedDepth, 2.4F));
    cell.object(note, 1, {2}, Values{}.text(noteText, "PILOT'S SURVEY 1960"));
    cell.object(church, 1, {3}, Values{}.text(objectName, "St. Test"));
    cell.object(trafficLine, 2, {14});
    cell.object(unlisted, 1, {4});
    cell.object(waterwayMark, 1, {4}, Values{}.text(markDescription, "12|x|R SPAR|"));
    cell.object(obstruction, 1, {5}, Values{}.real(soundedDepth, 1.5F));
    cell.object(annotation, 1, {3}, Values{}.text(annotationText, "TESTLAND"));
    cell.object(annotation, 1, {1}, Values{}.text(annotationText, "Test Bay"));
    cell.object(unknownClass, 1, {4});
    cell.object(soundingDatum, 4, region(3), Values{}.byte(verticalDatum, 23));
    return cell;
}

inline void write(const std::filesystem::path& path, const Bytes& bytes) {
    std::filesystem::create_directories(path.parent_path());
    std::ofstream output(path, std::ios::binary);
    output.exceptions(std::ios::failbit | std::ios::badbit);
    output.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
}

inline void write(const std::filesystem::path& path, std::string_view text) {
    write(path, Bytes(text.begin(), text.end()));
}

// A folder of charts as installed by CM93 programs, with cells of four
// scales around 40 N 74 W.
inline void writeCharts(const std::filesystem::path& folder) {
    write(folder / "CM93OBJ.DIC", classes);
    write(folder / "CM93ATTR" / "ATTRLUT.DIC", attributes);
    write(folder / "03600840" / "A" / "03600840.A", coast(280, 30, 20).encoded());
    write(folder / "03840852" / "C" / "03840852.C", coast(284, 38, 4).encoded());
    write(folder / "03900858" / "D" / "03900858.d", coast(286, 40, 1).encoded());
    write(folder / "03900858" / "F" / "03900858.F", coast(286, 40, 1. / 3).encoded());
}

} // namespace chart::cm93_fixture
