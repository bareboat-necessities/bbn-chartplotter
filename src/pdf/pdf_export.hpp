/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "portrayal/scene.hpp"

#include <filesystem>
#include <span>
#include <string_view>

namespace chart {

struct PortrayalAtlas;
struct ChartFurnitureData;
struct MarinaFacility;
struct PdfTideTables;

struct PdfPaperLayout {
    std::span<const ChartFurnitureData> cells;
    std::optional<EncOrigin> magnetic_point;
    const PdfTideTables* tides{};
    std::span<const MarinaFacility> marinas;
    bool source_notes{};
};

// The graticule adds coordinate lines and a scale frame in a margin around the chart.
void export_pdf(const std::filesystem::path& destination, const RenderScene& scene,
                const PortrayalAtlas& atlas, std::string_view title, double scale_denominator = 0,
                const PdfPaperLayout* paper = nullptr, bool graticule = true);
void export_pdf_furniture_reference(const std::filesystem::path& destination);

} // namespace chart
