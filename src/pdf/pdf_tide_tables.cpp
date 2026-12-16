/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "platform/files.hpp"
#include "pdf/pdf_tide_tables.hpp"
#include "util/gdal_registration.hpp"

#include <cpl_string.h>
#include <gdal_priv.h>
#include <ogrsf_frmts.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <locale>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <string_view>
#include <utility>

namespace chart {
namespace {

constexpr std::size_t station_rows_per_page = 12;
constexpr std::size_t stream_panels_per_page = 3;
constexpr double left = 36;
constexpr double right = pdf_tide_table_width - left;
constexpr std::string_view missing = "---";

std::string_view trim(std::string_view value) {
    constexpr std::string_view whitespace = " \t\r\n";
    const auto first = value.find_first_not_of(whitespace);
    if (first == std::string_view::npos) return {};
    return value.substr(first, value.find_last_not_of(whitespace) - first + 1);
}

bool utf8(std::string_view value) {
    return value.find('\0') == std::string_view::npos &&
           (value.empty() || CPLIsUTF8(value.data(), static_cast<int>(value.size())));
}

template <typename Number>
std::optional<Number> number(std::string_view text) {
    if (text.empty()) return std::nullopt;
    if (text.starts_with('+')) {
        text.remove_prefix(1);
        if (text.empty() || text.starts_with('-')) return std::nullopt;
    }
    Number value{};
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
    if (error != std::errc{} || end != text.data() + text.size() || !std::isfinite(value)) return std::nullopt;
    return value;
}

std::optional<std::vector<std::string>> csv_row(std::string_view line) {
    std::vector<std::string> fields;
    for (;;) {
        std::string field;
        if (line.starts_with('"')) {
            line.remove_prefix(1);
            for (;;) {
                const auto quote = line.find('"');
                if (quote == std::string_view::npos) return std::nullopt;
                field += line.substr(0, quote);
                line.remove_prefix(quote + 1);
                if (!line.starts_with('"')) break;
                field += '"';
                line.remove_prefix(1);
            }
            if (const auto next = line.find_first_not_of(" \t"); next != std::string_view::npos) {
                line.remove_prefix(next);
            } else {
                line = {};
            }
            if (!line.empty() && !line.starts_with(',')) return std::nullopt;
        } else {
            const auto separator = line.find(',');
            field = trim(line.substr(0, separator));
            if (field.find('"') != std::string::npos) return std::nullopt;
            if (separator == std::string_view::npos) line = {};
            else line.remove_prefix(separator);
        }
        fields.push_back(std::move(field));
        if (line.empty()) return fields;
        line.remove_prefix(1);
    }
}

void read_station_levels(const std::filesystem::path& path, PdfTideTables& tables) {
    std::ifstream input(path);
    if (!input) throw std::runtime_error("Cannot open tide-station CSV " + path.string());
    const std::vector<std::string> header{
        "station", "latitude", "longitude", "datum", "units", "mhhw", "mhw", "mlw",
    };
    std::string line;
    std::size_t line_number = 0;
    bool header_read = false;
    while (std::getline(input, line)) {
        ++line_number;
        std::string_view contents = line;
        if (line_number == 1 && contents.starts_with("\xEF\xBB\xBF")) contents.remove_prefix(3);
        contents = trim(contents);
        if (contents.empty()) continue;
        const auto failure = [&](const char* message) {
            return std::runtime_error(path.string() + ':' + std::to_string(line_number) + ": " + message);
        };
        if (contents.size() > 65'536 || !utf8(contents)) throw failure("invalid UTF-8 CSV record");
        auto columns = csv_row(contents);
        if (!header_read) {
            if (!columns || *columns != header) {
                throw failure("expected station,latitude,longitude,datum,units,mhhw,mhw,mlw header");
            }
            header_read = true;
            continue;
        }
        if (!columns || columns->size() != header.size()) throw failure("expected eight CSV fields");
        auto& fields = *columns;
        const auto latitude = number<double>(trim(fields[1]));
        const auto longitude = number<double>(trim(fields[2]));
        if (!latitude || !longitude || std::abs(*latitude) > 90 || std::abs(*longitude) > 180) {
            throw failure("invalid decimal-degree coordinates");
        }
        if (trim(fields[0]).empty() || trim(fields[3]).empty() || (fields[4] != "m" && fields[4] != "ft")) {
            throw failure("station, datum and units (m or ft) are required");
        }
        std::array<std::string, 3> heights;
        for (std::size_t index = 0; index < heights.size(); ++index) {
            const auto height = trim(fields[5 + index]);
            if (!height.empty() && !number<double>(height)) throw failure("invalid tidal height");
            heights[index] = height;
        }
        tables.stations.push_back({std::move(fields[0]), *latitude, *longitude, std::move(fields[3]),
                                  std::move(fields[4]), std::move(heights)});
    }
    if (input.bad()) throw std::runtime_error("Cannot read tide-station CSV " + path.string());
    if (!header_read) throw std::runtime_error("Missing header in tide-station CSV " + path.string());
    tables.station_source = path.filename().string();
}

std::string_view take_comma_field(std::string_view& value) {
    const auto separator = value.find(',');
    const auto field = trim(value.substr(0, separator));
    if (separator == std::string_view::npos) value = {};
    else value.remove_prefix(separator + 1);
    return field;
}

std::string_view field(const OGRFeature& feature, const char* name) {
    const int index = feature.GetFieldIndex(name);
    if (index < 0 || !feature.IsFieldSetAndNotNull(index)) return {};
    return trim(feature.GetFieldAsString(index));
}

std::optional<TidalStreamPanel> stream_panel(std::string_view encoded, std::string_view location,
                                            std::string_view information, std::string_view cell) {
    // IHO S-57 Appendix A, TS_TSP. Preserve empty direction and rate fields.
    if (std::ranges::count(encoded, ',') != 28 || !utf8(encoded)) return std::nullopt;
    TidalStreamPanel panel;
    panel.station_number = take_comma_field(encoded);
    panel.reference_station = take_comma_field(encoded);
    panel.water_level = take_comma_field(encoded);
    if (panel.reference_station.empty() || (panel.water_level != "HW" && panel.water_level != "LW")) {
        return std::nullopt;
    }
    if (utf8(location)) panel.location = location;
    panel.tide_type = information == "Neaps" ? "Neap rate" : information == "Mean" ? "Mean rate" : "Mean spring rate";
    panel.source_cell = cell;
    for (auto& hour : panel.hours) {
        const auto direction = take_comma_field(encoded);
        const auto rate = take_comma_field(encoded);
        hour.direction_degrees = number<int>(direction);
        if (!direction.empty() && (!hour.direction_degrees || *hour.direction_degrees < 0 || *hour.direction_degrees > 360)) {
            return std::nullopt;
        }
        if (!rate.empty()) {
            const auto value = number<double>(rate);
            if (!value || *value < 0) return std::nullopt;
            hour.rate_knots = rate;
        }
    }
    return panel;
}

void read_stream_panels(const std::filesystem::path& path, PdfTideTables& tables) {
    const char* const drivers[]{"S57", nullptr};
    const char* const options[]{"UPDATES=APPLY", "RECODE_BY_DSSI=ON", nullptr};
    const std::unique_ptr<GDALDataset, decltype(&GDALClose)> dataset(
        static_cast<GDALDataset*>(GDALOpenEx(chart::platform::narrow(path).c_str(), GDAL_OF_VECTOR, drivers, options, nullptr)), &GDALClose);
    if (!dataset) throw std::runtime_error("Cannot read tidal stream panels from " + path.string());
    auto* layer = dataset->GetLayerByName("TS_PAD");
    if (!layer) return;
    const auto cell = path.stem().string();
    using Feature = std::unique_ptr<OGRFeature, decltype(&OGRFeature::DestroyFeature)>;
    while (auto feature = Feature(layer->GetNextFeature(), &OGRFeature::DestroyFeature)) {
        const auto encoded = field(*feature, "TS_TSP");
        if (encoded.empty()) continue;
        auto panel = stream_panel(encoded, field(*feature, "OBJNAM"),
                                  field(*feature, "INFORM"), cell);
        if (panel) tables.streams.push_back(std::move(*panel));
        else std::clog << "Ignoring malformed TS_TSP in " << cell << " (feature " << feature->GetFID() << ")\n";
    }
}

void ink(cairo_t* context) {
    cairo_set_source_rgb(context, 0.12, 0.17, 0.21);
}

void text(cairo_t* context, std::string_view label, double x, double y, double size,
          double available_width, bool bold = false, bool centered = false) {
    if (!utf8(label)) return;
    const std::string content(label);
    cairo_select_font_face(context, "DejaVu Sans", CAIRO_FONT_SLANT_NORMAL,
                           bold ? CAIRO_FONT_WEIGHT_BOLD : CAIRO_FONT_WEIGHT_NORMAL);
    cairo_set_font_size(context, size);
    cairo_text_extents_t extents{};
    cairo_text_extents(context, content.c_str(), &extents);
    if (extents.width > available_width) {
        cairo_set_font_size(context, size * available_width / extents.width);
        cairo_text_extents(context, content.c_str(), &extents);
    }
    cairo_move_to(context, x - extents.x_bearing - (centered ? extents.width / 2 : 0), y);
    cairo_show_text(context, content.c_str());
    cairo_new_path(context);
}

void rule(cairo_t* context, double y, bool prominent = false) {
    cairo_set_source_rgb(context, 0.43, 0.49, 0.52);
    cairo_set_line_width(context, prominent ? 0.85 : 0.4);
    cairo_move_to(context, left, y);
    cairo_line_to(context, right, y);
    cairo_stroke(context);
    ink(context);
}

void tint(cairo_t* context, double top, double height) {
    cairo_set_source_rgb(context, 0.90, 0.94, 0.96);
    cairo_rectangle(context, left, top, right - left, height);
    cairo_fill(context);
    ink(context);
}

std::string coordinate(double value, char positive, char negative) {
    std::ostringstream result;
    result.imbue(std::locale::classic());
    result << std::fixed << std::setprecision(5) << std::abs(value) << "° " << (value < 0 ? negative : positive);
    return std::move(result).str();
}

std::string direction_label(int value) {
    std::ostringstream direction;
    direction.imbue(std::locale::classic());
    direction << std::setfill('0') << std::setw(3) << value << "°";
    return std::move(direction).str();
}

void title(cairo_t* context, std::string_view title_text, std::string_view subtitle) {
    ink(context);
    text(context, title_text, left, 54, 23, right - left, true);
    text(context, subtitle, left, 77, 10, right - left);
    rule(context, 94, true);
}

void draw_station_page(cairo_t* context, std::span<const TideStationLevels> rows,
                       std::string_view source) {
    title(context, "H30  Tidal station levels", "Heights are relative to the datum shown for each station");
    constexpr std::array<double, 7> x{left + 8, 258, 473, 621, 699, 801, 899};
    tint(context, 122, 38);
    for (std::size_t index = 0; index < x.size(); ++index) {
        constexpr std::array<std::string_view, 7> headers{"Station", "Latitude / longitude", "Datum", "Units",
                                                          "Mean higher", "Mean high", "Mean low"};
        text(context, headers[index], x[index], 145 - (index >= 4 ? 7 : 0), 10, 145, true, index >= 4);
        if (index >= 4) text(context, index == 4 ? "high water" : "water", x[index], 152, 10, 82, true, true);
    }
    double y = 179;
    for (const auto& row : rows) {
        text(context, row.station, x[0], y, 10, x[1] - x[0] - 12);
        const auto position = coordinate(row.latitude, 'N', 'S') + " / " + coordinate(row.longitude, 'E', 'W');
        text(context, position, x[1], y, 10, x[2] - x[1] - 12);
        text(context, row.datum, x[2], y, 10, x[3] - x[2] - 12);
        text(context, row.units, x[3], y, 10, 41);
        for (std::size_t index = 0; index < row.heights.size(); ++index) {
            const auto& value = row.heights[index];
            text(context, value.empty() ? missing : value, x[4 + index], y, 10, 85, false, true);
        }
        rule(context, y + 8);
        y += 27;
    }
    text(context, "---  Height unavailable", left, 523, 9, right - left);
    text(context, source, left, 540, 9, right - left);
}

void draw_stream_panel(cairo_t* context, const TidalStreamPanel& panel, double top) {
    const auto& location = panel.location.empty() ? panel.reference_station : panel.location;
    text(context, location, left, top + 12, 13, right - left, true);
    std::string timing = panel.water_level == "HW" ? "High water at " : "Low water at ";
    timing += panel.reference_station;
    if (!panel.station_number.empty()) timing += " (" + panel.station_number + ')';
    if (!panel.tide_type.empty()) timing += "  ·  " + panel.tide_type;
    if (!panel.source_cell.empty()) timing += "  ·  S-57 cell " + panel.source_cell;
    text(context, timing, left, top + 28, 9, right - left);
    constexpr double label_width = 147;
    constexpr double column_width = (right - left - label_width) / 13;
    tint(context, top + 40, 22);
    text(context, "Hours from reference tide", left + 8, top + 54, 9, label_width - 12, true);
    text(context, "Direction (true)", left + 8, top + 77, 10, label_width - 12);
    text(context, "Rate (kn)", left + 8, top + 96, 10, label_width - 12);
    for (std::size_t index = 0; index < panel.hours.size(); ++index) {
        const auto hour = static_cast<int>(index) - 6;
        const auto heading = (hour > 0 ? "+" : "") + std::to_string(hour);
        const auto x = left + label_width + (index + 0.5) * column_width;
        const auto& value = panel.hours[index];
        text(context, heading, x, top + 54, 10, column_width - 5, true, true);
        const auto direction = value.direction_degrees ? direction_label(*value.direction_degrees) : std::string(missing);
        text(context, direction, x, top + 77, 10, column_width - 5, false, true);
        auto rate = value.rate_knots.empty() ? std::string(missing) : value.rate_knots;
        if (!value.direction_degrees && number<double>(value.rate_knots) == 0.0) rate += " (slack)";
        text(context, rate, x, top + 96, 10, column_width - 5, false, true);
    }
    rule(context, top + 105);
}

void draw_stream_page(cairo_t* context, std::span<const TidalStreamPanel> panels) {
    title(context, "H31  Tidal stream panels", "Hourly direction and rate from S-57 tidal stream panel records");
    double top = 116;
    for (const auto& panel : panels) {
        draw_stream_panel(context, panel, top);
        top += 132;
    }
    text(context, "---  Value unavailable    ·    0.0 (slack)  Zero rate with no direction", left, 540, 9, right - left);
}

std::size_t page_count(std::size_t entries, std::size_t per_page) {
    return entries / per_page + (entries % per_page != 0);
}

} // namespace

PdfTideTables read_pdf_tide_tables(std::span<const std::filesystem::path> cells,
                                 const std::filesystem::path& station_csv) {
    PdfTideTables tables;
    if (!station_csv.empty()) read_station_levels(station_csv, tables);
    if (!cells.empty()) registerGdalDrivers();
    for (const auto& cell : cells) read_stream_panels(cell, tables);
    return tables;
}

std::size_t pdf_tide_table_page_count(const PdfTideTables& tables) {
    return page_count(tables.stations.size(), station_rows_per_page) + page_count(tables.streams.size(), stream_panels_per_page);
}

void draw_pdf_tide_table_page(cairo_t* context, const PdfTideTables& tables, std::size_t page) {
    const auto station_pages = page_count(tables.stations.size(), station_rows_per_page);
    if (page >= pdf_tide_table_page_count(tables)) throw std::out_of_range("Tide table page index");
    if (page < station_pages) {
        const auto offset = page * station_rows_per_page;
        const auto count = std::min(station_rows_per_page, tables.stations.size() - offset);
        draw_station_page(context, std::span(tables.stations).subspan(offset, count), "Station data from " + tables.station_source);
    } else {
        const auto offset = (page - station_pages) * stream_panels_per_page;
        const auto count = std::min(stream_panels_per_page, tables.streams.size() - offset);
        draw_stream_page(context, std::span(tables.streams).subspan(offset, count));
    }
}

} // namespace chart
