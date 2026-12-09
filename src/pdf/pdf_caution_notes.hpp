/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "portrayal/scene.hpp"

#include <cairo.h>

#include <span>
#include <string>
#include <vector>

namespace chart {

struct PdfCautionNote {
    std::string title;
    std::string information;
    std::string document;
    std::vector<std::string> locations;
};

struct PdfCautionLine {
    enum class Style { title, text, source };
    std::string text;
    double baseline;
    Style style;
};

struct PdfCautionPage {
    std::vector<PdfCautionLine> lines;
};

inline constexpr double pdf_caution_page_width = 978;
inline constexpr double pdf_caution_page_height = 570;

std::vector<PdfCautionNote> read_pdf_caution_notes(std::span<const FeatureInfo> features, EncOrigin origin);
std::vector<PdfCautionPage> layout_pdf_caution_notes(cairo_t* context, std::span<const PdfCautionNote> notes);
void draw_pdf_caution_page(cairo_t* context, const PdfCautionPage& page);

} // namespace chart
