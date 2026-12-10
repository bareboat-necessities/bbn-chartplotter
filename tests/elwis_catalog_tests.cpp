/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "downloader/elwis_catalog.hpp"

#include <cstdlib>
#include <fstream>
#include <iostream>
#include <stdexcept>

namespace {

namespace fs = std::filesystem;
constexpr char feedStart[] = "<feed xmlns='http://www.w3.org/2005/Atom'>";
constexpr std::string_view prefix = "https://www.elwis.de/DE/dynamisch/IENC/File:";

void require(bool condition, std::string_view message) {
    if (!condition) throw std::runtime_error(std::string(message));
}

struct Scratch {
    fs::path directory;
    Scratch() {
        auto name = (fs::temp_directory_path() / "elwis-catalogue-XXXXXX").string();
        require(mkdtemp(name.data()) != nullptr, "Cannot create fixture directory");
        directory = name;
    }
    ~Scratch() {
        std::error_code ignored;
        fs::remove_all(directory, ignored);
    }
    fs::path write(std::string_view content) const {
        const auto path = directory / "feed.xml";
        std::ofstream out(path, std::ios::binary);
        out << content;
        require(static_cast<bool>(out), "Cannot write catalogue fixture");
        return path;
    }
};

std::string entry(std::string_view version, std::string_view title, std::string_view encodedTitle) {
    return "<entry><id>" + std::string(prefix) + std::string(version) + ".zip</id><title>" +
        std::string(title) + "</title><link href='" + std::string(prefix) + std::string(version) +
        ":%20" + std::string(encodedTitle) + "'/></entry>";
}

void catalogue(const Scratch& fixture) {
    const auto input = fixture.write(feedStart + entry("WW28_2024-12-17_130_137", "Lahn", "Lahn") +
        entry("WW155_2025-03-28_30_98", "Peene", "Peene") +
        entry("WW82_2026-08-03_0_69", "Untere Havel-Wasserstraße (Spandau - Plaue)",
              "Untere Havel-Wasserstraße (Spandau - Plaue)") + "</feed>");
    const auto packages = chart::readElwisPackages(input);
    require(packages.size() == 3 && packages[0].id == "WW28" &&
        packages[0].url == std::string(prefix) + "WW28_2024-12-17_130_137:%20Lahn",
        "Use the Atom download link and stable waterway identity");
    require(packages[2].url == std::string(prefix) +
        "WW82_2026-08-03_0_69:%20Untere%20Havel-Wasserstra%C3%9Fe%20%28Spandau%20-%20Plaue%29",
        "Percent-encode the Atom path without escaping its existing percent triplets");
    const auto cells = chart::readElwisCatalogue(input);
    require(cells.size() == 16 && cells[0].provider == chart::ChartProvider::elwis &&
        cells[0].cell == "1W7LA130" && cells[0].edition == "4" && cells[0].update == "0" &&
        cells[0].issueDate == "2024-12-17" && cells[0].usage == 7 && cells[0].compilationScale == 1000000 &&
        cells[0].packageBytes == 124196 && cells[0].coverage.size() == 1 &&
        cells[0].coverage.front() == chart::Bounds{7.5946379, 50.2924344, 7.680331, 50.3319212},
        "Retain verified catalog bounds, edition, size and inland usage for the exact package version");
    for (std::size_t i = 1; i <= 7; ++i) {
        require(cells[i].cell != "1W7LA130" && cells[i].packageId == "WW155" &&
            cells[i].packageUrl == packages[1].url && cells[i].packageVersion == packages[1].version,
            "Independent chart cells must identify the same waterway download");
    }
    const auto replacement = fixture.write(feedStart + entry("WW28_2026-12-10_130_137", "Lahn", "Lahn") +
        entry("WW222_2026-12-10_0_4", "New waterway", "New%20waterway") + "</feed>");
    const auto newer = chart::readElwisCatalogue(replacement);
    require(newer.size() == 1 && newer[0].packageId == "WW28" && newer[0].packageVersion != cells[0].packageVersion &&
        newer[0].edition.empty() && newer[0].update.empty() && newer[0].issueDate.empty() &&
        newer[0].packageBytes == 0 && newer[0].coverage == cells[0].coverage,
        "Use known geographic hints for newer versions without asserting old release fields");

    const auto mixed = fixture.write(feedStart + entry("WW53_2025-03-26_0_25", "Hunte", "Hunte") + "</feed>");
    const auto mixedCells = chart::readElwisCatalogue(mixed);
    require(mixedCells.size() == 2 && mixedCells[0].usage == 4 &&
        mixedCells[0].producer == "Bundesamt für Seeschifffahrt und Hydrographie",
        "Keep cell producer and raw usage distinct from ELWIS delivery attribution");
}

void rejectsBadSnapshots(const Scratch& fixture) {
    const auto validEntry = entry("WW28_2024-12-17_130_137", "Lahn", "Lahn");
    const auto rejects = [&](std::string_view input, std::stop_token stop = {}) {
        try {
            (void)chart::readElwisPackages(fixture.write(input), stop);
            return false;
        } catch (const std::runtime_error&) {
            return true;
        }
    };
    require(rejects("<html><body>temporary outage</body></html>"),
        "Reject a website error response with XML syntax");
    require(rejects(feedStart + validEntry), "Reject a truncated response even after a complete entry");
    require(rejects(feedStart + validEntry + validEntry + "</feed>"), "Reject duplicate package IDs");
    require(rejects(feedStart + validEntry + "<link rel='next' href='elsewhere'/></feed>"),
        "Reject a partial paginated snapshot");
    std::string tooMany = feedStart;
    for (unsigned index = 0; index < 257; ++index) {
        tooMany += entry("WW" + std::to_string(index + 1) + "_2026-12-10_0_1", "Channel", "Channel");
    }
    require(rejects(tooMany + "</feed>"), "Reject waterway package count overflow");
    require(rejects(feedStart + entry("WW28_2026-02-31_130_137", "Lahn", "Lahn") + "</feed>"),
        "Reject a malformed release date");
    require(rejects(feedStart + entry("WW28_2024-12-17_130_137", "Lahn", "Lahn%Q4") + "</feed>"),
        "Reject invalid percent encoding in an official download URL");
    require(rejects(std::string("<!DOCTYPE feed [<!ENTITY example 'Lahn'>]>") + feedStart + validEntry + "</feed>"),
        "Reject entities and DTDs");
    require(rejects(std::string(chart::elwisCatalogueBytes + 1, ' ')), "Reject catalogue byte overflow");
    std::stop_source cancelled;
    cancelled.request_stop();
    require(rejects(feedStart + validEntry + "</feed>", cancelled.get_token()), "Reject a cancelled catalogue scan");
}

} // namespace

int main() {
    try {
        const Scratch fixture;
        catalogue(fixture);
        rejectsBadSnapshots(fixture);
    } catch (const std::exception& failure) {
        std::cerr << failure.what() << '\n';
        return 1;
    }
}
