/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "relief/relief_loader.hpp"
#include "relief/vertical_datum.hpp"

#include <gdal_priv.h>
#include <ogrsf_frmts.h>

#include <cmath>
#include <filesystem>
#include <initializer_list>
#include <iostream>
#include <memory>
#include <numbers>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

namespace {

using chart::VerticalDatum;

void require(bool condition, const std::string& message) {
    if (!condition) throw std::runtime_error(message);
}

double longitudeOf(double x) { return x / chart::metersPerDegree; }

double latitudeOf(double y) {
    constexpr double degree = std::numbers::pi / 180;
    return std::atan(std::sinh(y * degree / chart::metersPerDegree)) / degree;
}

void testDatumNames() {
    require(VerticalDatum::s57(12, "x").id == "S57:12" && VerticalDatum::s57(12, "x").name() == "MLLW" &&
                VerticalDatum::s57(23, "x").name() == "LAT",
            "S-57 VERDAT codes must name their datums");
    require(!VerticalDatum::s57(24, "x").known() && !VerticalDatum::s57(0, "x").known() &&
                !VerticalDatum::s57(31, "x").known() && VerticalDatum::s57(99, "a") != VerticalDatum::s57(99, "b"),
            "Local, missing and invalid VERDAT codes must be unknown datums of their own source");
    require(chart::chartDatumName("12") == "MLLW" && chart::chartDatumName("24") == "local datum" &&
                chart::chartDatumName("30") == "HAT" && chart::chartDatumName("LAT") == "LAT" &&
                chart::chartDatumName("").empty(),
            "A charted datum must show its S-57 name or its own text");
    require(chart::chartDatumName("0") == "datum 0" && chart::chartDatumName("31") == "datum 31",
            "A datum code outside the S-57 list must stay visible without a guessed name");
}

void testUsgsCatalogue() {
    const auto navd = chart::usgsCatalogueDatum(
        R"({"features":[{"attributes":{"VerticalDatum":"NAVD 88"}},{"attributes":{"VerticalDatum":"NAVD88"}}]})");
    const auto mixed = chart::usgsCatalogueDatum(
        R"({"features":[{"attributes":{"VerticalDatum":"NAVD 88"}},{"attributes":{"VerticalDatum":"NGVD 29"}}]})");
    require(navd == VerticalDatum::navd88() && mixed && !mixed->known() && mixed->id.find("NGVD 29") != std::string::npos,
            "A 3DEP catalogue answer did not give the datums of its DEMs");
    require(!chart::usgsCatalogueDatum(R"({"error":{"code":500,"message":"Error performing query operation"}})") &&
                !chart::usgsCatalogueDatum(R"({"features":[]})") && !chart::usgsCatalogueDatum(""),
            "A 3DEP service error or empty catalogue would be recorded as a datum");
}

void writeCoastlineCell(const std::filesystem::path& encPath, chart::Point west, chart::Point east) {
    std::filesystem::create_directories(encPath.parent_path());
    {
        auto* driver = GetGDALDriverManager()->GetDriverByName("S57");
        require(driver, "S-57 fixture driver is unavailable");
        const char* options[]{"S57_CSCL=14000", "S57_SDAT=12", nullptr};
        const std::unique_ptr<GDALDataset, decltype(&GDALClose)> cell(
            driver->Create(encPath.c_str(), 0, 0, 0, GDT_Unknown, options), GDALClose);
        require(cell != nullptr, "Cannot create the coastline fixture");
        const auto write = [&](const char* name, const OGRGeometry* geometry,
                               std::initializer_list<std::pair<const char*, int>> fields) {
            auto* layer = cell->GetLayerByName(name);
            require(layer, "Cannot find the coastline fixture layer");
            const std::unique_ptr<OGRFeature, decltype(&OGRFeature::DestroyFeature)> feature(
                OGRFeature::CreateFeature(layer->GetLayerDefn()), &OGRFeature::DestroyFeature);
            for (const auto& [field, value] : fields) feature->SetField(field, value);
            if (geometry) {
                require(feature->SetGeometry(geometry) == OGRERR_NONE, "Cannot set the coastline fixture geometry");
            } else {
                for (const auto& [field, value] : std::initializer_list<std::pair<const char*, int>>{
                         {"NAME_RCNM", 130}, {"NAME_RCID", 1}, {"ORNT", 1}, {"USAG", 1}, {"MASK", 2}}) {
                    feature->SetField(field, 1, &value);
                }
            }
            require(layer->CreateFeature(feature.get()) == OGRERR_NONE, "Cannot write S-57 coastline fixture record");
        };
        const auto latitude = latitudeOf(west.y);
        const OGRPoint start(longitudeOf(west.x), latitude);
        const OGRPoint end(longitudeOf(east.x), latitude);
        write("ConnectedNode", &start, {{"RCNM", 120}, {"RCID", 1}, {"RVER", 1}, {"RUIN", 1}});
        write("ConnectedNode", &end, {{"RCNM", 120}, {"RCID", 2}, {"RVER", 1}, {"RUIN", 1}});
        OGRLineString edge;
        edge.addPoint(longitudeOf(std::lerp(west.x, east.x, 0.25)), latitude);
        edge.addPoint(longitudeOf(std::lerp(west.x, east.x, 0.75)), latitude);
        write("Edge", &edge, {{"RCNM", 130}, {"RCID", 1}, {"RVER", 1}, {"RUIN", 1},
            {"NAME_RCNM_0", 120}, {"NAME_RCID_0", 1}, {"ORNT_0", 255}, {"USAG_0", 255},
            {"TOPI_0", 1}, {"MASK_0", 255}, {"NAME_RCNM_1", 120}, {"NAME_RCID_1", 2},
            {"ORNT_1", 255}, {"USAG_1", 255}, {"TOPI_1", 2}, {"MASK_1", 255}});
        write("COALNE", nullptr, {{"RCID", 1}, {"PRIM", 2}, {"GRUP", 2}, {"OBJL", 30}, {"RVER", 1},
            {"FIDN", 1}, {"FIDS", 1}, {"AGEN", 540}});
    }
}

} // namespace

int main(int argc, char** argv) {
    try {
        GDALAllRegister();
        if (argc == 3 && std::string_view(argv[1]) == "--write-enc-fixture") {
            writeCoastlineCell(argv[2], chart::mercator(-71.05, 42.35), chart::mercator(-71.03, 42.35));
            return 0;
        }
        if (argc != 1) throw std::invalid_argument("Usage: relief-datum-tests [--write-enc-fixture FILE.000]");
        testDatumNames();
        testUsgsCatalogue();
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
