#pragma once
#include "operation.hpp"
#include "view.hpp"
#include <filesystem>
namespace chart_api::chart {
class Engine;
enum class PdfSource { chart1, noaa, local, url };
enum class PdfLayout { chart, paper, furnitureReference };
struct PdfRequest {
    std::filesystem::path output;
    PdfSource source{PdfSource::chart1};
    std::string input; // NOAA ID, local file or exchange-set URL
    std::filesystem::path chart1Archive;
    std::string panel;
    PdfLayout layout{PdfLayout::chart};
    std::optional<double> scale;
    bool grid{true}, tables{};
    std::optional<GeoPosition> magneticPoint;
    std::filesystem::path tideStations;
};
// Takes an immutable snapshot of the engine's portrayal and acquisition settings.
Result<Operation> exportPdf(Engine&, PdfRequest);
} // namespace chart_api::chart
