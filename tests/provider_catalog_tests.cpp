/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "downloader/usace_catalog.hpp"
#include "charts/inventory_store.hpp"

#include <array>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>

namespace {

namespace fs = std::filesystem;
using namespace chart;

constexpr std::string_view header = R"(<IENCU37ProductCatalog>
    <Header><ref_spec_vers>1</ref_spec_vers></Header>
)";
constexpr std::string_view footer = "</IENCU37ProductCatalog>";

std::string cell(std::string_view id, std::string_view size, std::string_view coverage, std::string_view date,
                 std::string_view packageOrigin = "https://ienccloud.us") {
    return "<Cell><name>" + std::string(id) + R"(</name>
        <location><from>Former Lock</from><to>Engineers' Landing</to></location>
        <river_name>Test &amp; Branch</river_name>
        <area>)" + std::string(coverage) + R"(</area>
        <edition>10.12</edition>
        <shp_file><location>https://example.test/shapes.zip</location></shp_file>
        <s57_file><location>)" + std::string(packageOrigin) + "/ienc_s57/" + std::string(id) +
        ".zip</location><date_posted>" + std::string(date) +
        "</date_posted><time_posted>06:15</time_posted><file_size>" + std::string(size) +
        "</file_size></s57_file></Cell>";
}

void write(const fs::path& path, std::string_view contents) {
    std::ofstream output(path);
    output.exceptions(std::ios::failbit | std::ios::badbit);
    output << contents;
    output.close();
}

void expect(bool condition, std::string_view detail) {
    if (!condition) throw std::runtime_error(std::string(detail));
}

void rejects(const fs::path& path, std::string_view contents, std::string_view detail) {
    write(path, contents);
    bool rejected{};
    try {
        (void)readUsaceCatalogue(path);
    } catch (const std::runtime_error&) {
        rejected = true;
    }
    expect(rejected, detail);
}

void testUsace(const fs::path& path) {
    constexpr auto coverage = "<west>-81</west><south>39</south><east>-80</east><north>40</north>";
    constexpr auto wrapped = "<west>178</west><south>37</south><east>-179</east><north>39</north>";
    const auto first = cell("U37ZZ001", "7.7 MB", coverage, "02/29/2024");
    const auto second = cell("U37ZZ010", "7. 7 MB", wrapped, "01/03/2025");
    const auto complete = std::string(header) + first + second + std::string(footer);
    write(path, complete);
    const auto result = readUsaceCatalogue(path);
    expect(result.size() == 2, "Both inland catalog cells must be read");
    const auto& chart = result.front();
    expect(chart.cell == "U37ZZ001" && chart.edition == "10" && chart.update == "12" &&
               chart.packageVersion == "10.12@2024-02-29T06:15", "Extract catalog identity and edition/update");
    expect(chart.issueDate == "2024-02-29" && chart.packageBytes == 7'700'000 &&
               chart.packageId == chart.cell && chart.packageUrl == "https://ienccloud.us/ienc_s57/U37ZZ001.zip",
           "Preserve posted date and acquisition metadata");
    expect(chart.title == "Test & Branch — Former Lock to Engineers' Landing" &&
               chart.coverage == std::vector<Bounds>{{-81, 39, -80, 40}} &&
               chart.compilationScale == 0 && chart.usage == 0,
           "Keep discovery bounds without fabricating scale or usage");
    expect(result.back().coverage == std::vector<Bounds>{{178, 37, 181, 39}} &&
               result.back().packageBytes == 0, "Unwrap dateline bounds and ignore unparseable size hints");

    auto secondDelivery = chart;
    secondDelivery.provider = ChartProvider::elwis;
    expect(chart.id() != secondDelivery.id(), "Cell names are provider qualified");
    expect(providerPackagePath(path, chart) != providerPackagePath(path, secondDelivery),
           "Unrelated providers must retain separate package artifacts");
    auto samePackage = chart;
    samePackage.cell = "U37ZZ002";
    expect(chart.id() != samePackage.id() &&
           providerPackagePath(path, chart) == providerPackagePath(path, samePackage),
           "Cells in one package share an artifact while keeping distinct identities");
    const auto cache = path.parent_path() / "cache";
    const auto catalogue = providerCataloguePath(cache, ChartProvider::usace);
    fs::create_directories(catalogue.parent_path());
    write(catalogue, complete);
    const auto cached = openProviderCatalogue(ChartProvider::usace, cache, {}, true, {});
    expect(cached->size() == 2 && cached->contains(chart.id()), "Offline startup uses the saved provider catalogue");
    InventoryStore store(cache / "test.sqlite");
    InventoryRevision advertised;
    advertised.identity = chart.id();
    advertised.cell = chart.inventoryCell(cache);
    advertised.cell.fingerprint = "test-fingerprint";
    store.replaceCatalogue("provider", "complete-1", std::span{&advertised, 1}, {}, true);
    store.replaceCatalogue("provider", "complete-2", {}, {}, true);
    const auto removed = store.active("provider", chart.id());
    expect(removed && removed->status == InventoryStatus::withdrawn,
           "A confirmed catalogue removal preserves the withdrawn identity");

    std::stop_source stopped;
    stopped.request_stop();
    bool canceled{};
    try {
        (void)readUsaceCatalogue(path, stopped.get_token());
    } catch (const std::runtime_error&) {
        canceled = true;
    }
    expect(canceled, "Catalog reads respond to cancellation");

    rejects(path, std::string(header) + first, "A truncated response must not yield a partial snapshot");
    rejects(path, std::string(header) + first + "<next>other-page</next>" + std::string(footer),
            "An unknown pagination element must not yield a partial snapshot");
    rejects(path, std::string(header) + first + first + std::string(footer), "Duplicate cells invalidate a snapshot");
    rejects(path, std::string(header) + first + cell("U37ZZ010", "", coverage, "02/29/2025") + std::string(footer),
            "A damaged cell must not silently disappear from a snapshot");
    rejects(path, std::string(header) + cell("U37ZZ001", "", coverage, "02/28/2025", "https://ienccloud.us.test") +
                  std::string(footer), "Packages must stay on the USACE distribution origin");
    rejects(path, "<html><body>Unavailable</body></html>", "A server error page must not look like an empty catalog");
    rejects(path, "<!DOCTYPE IENCU37ProductCatalog []>" + complete, "Catalogs must reject document type declarations");
    rejects(path, std::string(header) + first + "<Cell>" + std::string(1100, 'x') + "</Cell>" + std::string(footer),
            "An incomplete record must invalidate the snapshot");
    rejects(path, std::string(maxUsaceCatalogueBytes + 1, ' '), "Catalog size limits must apply before parsing");
}

} // namespace

int main() {
    const auto pattern = (fs::temp_directory_path() / "bbn-provider-catalog-XXXXXX").string();
    auto temp = pattern;
    if (!::mkdtemp(temp.data())) {
        std::cerr << "Cannot create a temporary catalog fixture\n";
        return 1;
    }
    try {
        testUsace(fs::path(temp) / "usace.xml");
        fs::remove_all(temp);
    } catch (const std::exception& error) {
        std::error_code ignored;
        fs::remove_all(temp, ignored);
        std::cerr << error.what() << '\n';
        return 1;
    }
}
