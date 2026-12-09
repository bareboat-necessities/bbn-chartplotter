/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "pdf/pdf_caution_notes.hpp"
#include "portrayal/chart_projection.hpp"

#include <cpl_string.h>

#include <algorithm>
#include <cmath>
#include <iomanip>
#include <locale>
#include <map>
#include <numeric>
#include <sstream>
#include <string_view>
#include <tuple>
#include <utility>

namespace chart {
namespace {

constexpr double inset = 36;
constexpr double first_baseline = 99;
constexpr double last_baseline = pdf_caution_page_height - inset;
constexpr double line_height = 15;
constexpr double line_width = pdf_caution_page_width - 2 * inset;

std::string readable(std::string_view value) {
    if (value.empty() || !CPLIsUTF8(value.data(), static_cast<int>(value.size()))) return {};
    std::string result;
    bool space = false;
    for (const auto character : value) {
        const auto byte = static_cast<unsigned char>(character);
        if (byte <= 0x20 || byte == 0x7f) {
            space = true;
        } else {
            if (space && !result.empty()) result.push_back(' ');
            result.push_back(character);
            space = false;
        }
    }
    return result;
}

std::string attribute(std::string_view lines, std::string_view prefix, std::string_view labelled_prefix = {}) {
    while (!lines.empty()) {
        const auto newline = lines.find('\n');
        const auto line = lines.substr(0, newline);
        if (line.starts_with(prefix)) return readable(line.substr(prefix.size()));
        if (!labelled_prefix.empty() && line.starts_with(labelled_prefix)) {
            return readable(line.substr(labelled_prefix.size()));
        }
        if (newline == lines.npos) break;
        lines.remove_prefix(newline + 1);
    }
    return {};
}

std::string location(const FeatureInfo& feature, const Projection& projection) {
    std::string result = readable(feature.source_cell);
    if (!result.empty()) result = "ENC " + result;
    const auto& bounds = feature.bounds;
    if (!std::isfinite(bounds.min_x) || !std::isfinite(bounds.max_x) ||
        !std::isfinite(bounds.min_y) || !std::isfinite(bounds.max_y) ||
        bounds.min_x > bounds.max_x || bounds.min_y > bounds.max_y) {
        return result;
    }
    const auto x = std::midpoint(static_cast<double>(bounds.min_x), static_cast<double>(bounds.max_x));
    const auto y = std::midpoint(static_cast<double>(bounds.min_y), static_cast<double>(bounds.max_y));
    const auto latitude = projection.latitude(y);
    const auto longitude = std::remainder(projection.unwrapped_longitude(x), 360.0);
    std::ostringstream coordinates;
    coordinates.imbue(std::locale::classic());
    coordinates << std::fixed << std::setprecision(5)
                << std::abs(latitude) << "°" << (latitude < 0 ? 'S' : 'N') << ' '
                << std::abs(longitude) << "°" << (longitude < 0 ? 'W' : 'E');
    if (!result.empty()) result += "  ·  ";
    result += feature.dimension == 0 ? "Point " : "Extent centre ";
    return result + coordinates.str();
}

using Style = PdfCautionLine::Style;

void font(cairo_t* context, Style style) {
    const bool title = style == Style::title;
    cairo_select_font_face(context, "DejaVu Sans", CAIRO_FONT_SLANT_NORMAL,
                           title ? CAIRO_FONT_WEIGHT_BOLD : CAIRO_FONT_WEIGHT_NORMAL);
    cairo_set_font_size(context, title ? 12.0 : style == Style::source ? 9.0 : 10.5);
}

bool fits(cairo_t* context, const std::string& line) {
    cairo_text_extents_t extents;
    cairo_text_extents(context, line.c_str(), &extents);
    return extents.x_advance <= line_width;
}

bool utf8_continuation(char byte) {
    return (static_cast<unsigned char>(byte) & 0xc0U) == 0x80U;
}

std::vector<std::string> wrap(cairo_t* context, std::string_view value, Style style) {
    font(context, style);
    std::vector<std::string> lines;
    std::string line;
    while (!value.empty()) {
        const auto space = value.find(' ');
        const auto word = value.substr(0, space);
        value = space == value.npos ? std::string_view{} : value.substr(space + 1);
        if (word.empty()) continue;
        if (!line.empty() && !fits(context, line + ' ' + std::string(word))) {
            lines.push_back(std::move(line));
            line.clear();
        }
        if (!line.empty()) line += ' ';
        for (std::size_t start = 0; start < word.size();) {
            const auto remaining = word.substr(start);
            if (fits(context, line + std::string(remaining))) {
                line += remaining;
                break;
            }
            // A long unbroken word still needs to fit. Keep UTF-8 codepoints whole.
            auto end = start;
            std::size_t previous;
            do {
                previous = end;
                do {
                    ++end;
                } while (end < word.size() && utf8_continuation(word[end]));
            } while (end < word.size() && fits(context, line + std::string(word.substr(start, end - start))));
            const auto next = previous == start ? end : previous;
            line += word.substr(start, next - start);
            lines.push_back(std::move(line));
            line.clear();
            start = next;
        }
    }
    if (!line.empty()) lines.push_back(std::move(line));
    return lines;
}

} // namespace

std::vector<PdfCautionNote> read_pdf_caution_notes(std::span<const FeatureInfo> features, EncOrigin origin) {
    const Projection projection(origin.longitude, origin.latitude);
    std::vector<PdfCautionNote> notes;
    using Key = std::tuple<std::string, std::string, std::string>;
    std::map<Key, std::size_t> seen;
    for (const auto& feature : features) {
        if (feature.acronym != "CTNARE") continue;
        auto information = attribute(feature.attributes, "INFORM: ", "Information (INFORM): ");
        auto document = attribute(feature.attributes, "TXTDSC: ");
        if (information.empty() && document.empty()) continue;
        auto title = readable(feature.name);
        if (title.empty()) title = "Caution area";
        const auto [entry, inserted] = seen.try_emplace(Key{title, information, document}, notes.size());
        if (inserted) notes.push_back({std::move(title), std::move(information), std::move(document), {}});
        auto& locations = notes[entry->second].locations;
        auto reference = location(feature, projection);
        if (!reference.empty() && std::ranges::find(locations, reference) == locations.end()) {
            locations.push_back(std::move(reference));
        }
    }
    return notes;
}

std::vector<PdfCautionPage> layout_pdf_caution_notes(cairo_t* context, std::span<const PdfCautionNote> notes) {
    std::vector<PdfCautionPage> pages;
    if (notes.empty()) return pages;
    cairo_save(context);
    double baseline = first_baseline;
    pages.emplace_back();
    const auto new_page = [&] {
        pages.emplace_back();
        baseline = first_baseline;
    };
    const auto line = [&](std::string text, Style style) {
        pages.back().lines.push_back({std::move(text), baseline, style});
        baseline += line_height;
    };
    for (const auto& note : notes) {
        if (baseline + 2 * line_height > last_baseline) new_page();
        const auto heading = wrap(context, note.title, Style::title);
        for (const auto& text : heading) {
            if (baseline > last_baseline) new_page();
            line(text, Style::title);
        }
        const auto paragraph = [&](std::string_view contents, Style style) {
            for (auto text : wrap(context, contents, style)) {
                if (baseline > last_baseline) {
                    new_page();
                    line("Caution note continued", Style::title);
                }
                line(std::move(text), style);
            }
        };
        paragraph(note.information, Style::text);
        if (!note.document.empty()) paragraph("ENC document reference: " + note.document, Style::source);
        for (const auto& reference : note.locations) paragraph(reference, Style::source);
        baseline += line_height;
    }
    cairo_restore(context);
    return pages;
}

void draw_pdf_caution_page(cairo_t* context, const PdfCautionPage& page) {
    cairo_save(context);
    cairo_set_source_rgb(context, 0.12, 0.17, 0.21);
    cairo_select_font_face(context, "DejaVu Sans", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_BOLD);
    cairo_set_font_size(context, 24);
    cairo_move_to(context, inset, 54);
    cairo_show_text(context, "Caution notes");
    cairo_move_to(context, inset, 70);
    cairo_line_to(context, pdf_caution_page_width - inset, 70);
    cairo_set_line_width(context, 0.65);
    cairo_stroke(context);
    for (const auto& line : page.lines) {
        font(context, line.style);
        cairo_move_to(context, inset, line.baseline);
        cairo_show_text(context, line.text.c_str());
    }
    cairo_restore(context);
}

} // namespace chart
