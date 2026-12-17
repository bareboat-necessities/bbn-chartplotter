/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "platform/files.hpp"
#include "pdf/chart_reference_services.hpp"
#include "util/gdal_registration.hpp"

#include <gdal_priv.h>
#include <ogrsf_frmts.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <memory>
#include <stdexcept>
#include <string_view>

namespace chart {
namespace {

constexpr std::array<std::string_view, 34> service_names{
    "", "Visitors' berth", "Nautical club", "Boat hoist", "Sailmaker", "Boatyard",
    "Public inn", "Restaurant", "Chandler", "Provisions", "Doctor", "Pharmacy",
    "Water tap", "Fuel station", "Electricity", "Bottled gas", "Showers", "Laundry",
    "Public toilets", "Post box", "Public telephone", "Refuse bin", "Car park",
    "Boat and trailer parking", "Caravan site", "Camping site", "Sewage pump-out",
    "Emergency telephone", "Landing or launch site", "Visitors' mooring", "Scrubbing berth",
    "Picnic area", "Mechanics workshop", "Security service",
};

constexpr double title_height = 38;
constexpr double header_height = 25;
constexpr double row_padding = 8;
constexpr double line_height = 13;
constexpr double body_size = 9;

void font(cairo_t* context, double size, bool bold = false) {
    cairo_select_font_face(context, "DejaVu Sans", CAIRO_FONT_SLANT_NORMAL,
                           bold ? CAIRO_FONT_WEIGHT_BOLD : CAIRO_FONT_WEIGHT_NORMAL);
    cairo_set_font_size(context, size);
}

double advance(cairo_t* context, const std::string& value) {
    cairo_text_extents_t extents{};
    cairo_text_extents(context, value.c_str(), &extents);
    return extents.x_advance;
}

std::vector<std::string> wrap(cairo_t* context, std::string_view value, double width) {
    std::vector<std::string> lines;
    std::string line;
    while (!value.empty()) {
        const auto end = value.find_first_of(" \n\r\t");
        const auto word = value.substr(0, end);
        if (!word.empty()) {
            auto next = line.empty() ? std::string(word) : line + ' ' + std::string(word);
            if (!line.empty() && advance(context, next) > width) {
                lines.push_back(std::move(line));
                next = std::string(word);
            }
            line = std::move(next);
        }
        if (end == value.npos) break;
        value.remove_prefix(end + 1);
    }
    lines.push_back(std::move(line));
    return lines;
}

std::array<double, 3> column_widths(double width) {
    return {width * 0.30, width * 0.43, width * 0.27};
}

bool supply(int category) {
    return category == 8 || category == 9 || (category >= 12 && category <= 15);
}

std::string service_name(int category) {
    if (category > 0 && static_cast<std::size_t>(category) < service_names.size()) {
        return std::string(service_names[static_cast<std::size_t>(category)]);
    }
    return "Category " + std::to_string(category);
}

struct Row {
    std::array<std::vector<std::string>, 3> lines;

    [[nodiscard]] double height() const {
        return 2 * row_padding + line_height * std::max({lines[0].size(), lines[1].size(), lines[2].size()});
    }
};

Row layout_row(cairo_t* context, const MarinaFacility& facility, const std::array<double, 3>& widths) {
    std::string services;
    std::string supplies;
    for (const int category : facility.categories) {
        auto& target = supply(category) ? supplies : services;
        if (!target.empty()) target += " · ";
        target += service_name(category);
    }
    const auto name = facility.name.empty() ? "Unnamed facility" : facility.name;
    return {{wrap(context, name, widths[0] - 2 * row_padding),
             wrap(context, services.empty() ? "—" : services, widths[1] - 2 * row_padding),
             wrap(context, supplies.empty() ? "—" : supplies, widths[2] - 2 * row_padding)}};
}

void draw_text(cairo_t* context, const std::string& value, double x, double y, double width, double size) {
    cairo_save(context);
    const auto measured = advance(context, value);
    if (measured > width) cairo_set_font_size(context, size * width / measured);
    cairo_move_to(context, x, y);
    cairo_show_text(context, value.c_str());
    cairo_restore(context);
}

} // namespace

std::vector<MarinaFacility> read_marina_facilities(const std::filesystem::path& cell) {
    registerGdalDrivers();
    const char* const drivers[]{"S57", nullptr};
    const char* const options[]{"UPDATES=APPLY", "RECODE_BY_DSSI=ON", nullptr};
    const std::unique_ptr<GDALDataset, decltype(&GDALClose)> dataset(
        static_cast<GDALDataset*>(GDALOpenEx(chart::platform::narrow(cell).c_str(), GDAL_OF_VECTOR | GDAL_OF_VERBOSE_ERROR,
                                             drivers, options, nullptr)), &GDALClose);
    if (!dataset) {
        throw std::runtime_error("Cannot read marina services from " + cell.string());
    }
    auto* layer = dataset->GetLayerByName("SMCFAC");
    std::vector<MarinaFacility> facilities;
    if (!layer) return facilities;
    using Feature = std::unique_ptr<OGRFeature, decltype(&OGRFeature::DestroyFeature)>;
    for (Feature feature(layer->GetNextFeature(), &OGRFeature::DestroyFeature); feature;
         feature.reset(layer->GetNextFeature())) {
        MarinaFacility facility;
        facility.name = feature->GetFieldAsString("OBJNAM");
        if (facility.name.empty()) facility.name = feature->GetFieldAsString("NOBJNM");
        const auto index = feature->GetFieldIndex("CATSCF");
        if (index >= 0 && feature->IsFieldSetAndNotNull(index)) {
            const auto* const* categories = feature->GetFieldAsStringList(index);
            for (std::size_t i = 0; categories && categories[i]; ++i) {
                const std::string_view token(categories[i]);
                int code{};
                const auto [end, error] = std::from_chars(token.data(), token.data() + token.size(), code);
                if (error == std::errc{} && end == token.data() + token.size() && code > 0) {
                    facility.categories.push_back(code);
                }
            }
        }
        std::ranges::sort(facility.categories);
        facility.categories.erase(std::unique(facility.categories.begin(), facility.categories.end()),
                                  facility.categories.end());
        if (!facility.name.empty() || !facility.categories.empty()) {
            facilities.push_back(std::move(facility));
        }
    }
    std::ranges::stable_sort(facilities, {}, &MarinaFacility::name);
    return facilities;
}

double pdf_marina_facilities_height(cairo_t* context, std::span<const MarinaFacility> facilities, double width) {
    if (width < 180) throw std::invalid_argument("Marina table needs at least 180 PDF points of width");
    cairo_save(context);
    font(context, body_size);
    const auto widths = column_widths(width);
    double height = title_height + header_height;
    for (const auto& facility : facilities) height += layout_row(context, facility, widths).height();
    cairo_restore(context);
    return height;
}

double draw_pdf_marina_facilities(cairo_t* context, std::span<const MarinaFacility> facilities,
                                 double x, double y, double width) {
    if (width < 180) throw std::invalid_argument("Marina table needs at least 180 PDF points of width");
    cairo_save(context);
    cairo_set_source_rgb(context, 0.11, 0.17, 0.23);
    font(context, 17, true);
    draw_text(context, "Marina facilities", x, y + 16, width, 17);
    font(context, body_size);
    draw_text(context, "Reported small-craft services", x, y + 32, width, body_size);

    const auto widths = column_widths(width);
    double row_y = y + title_height;
    cairo_set_source_rgb(context, 0.13, 0.26, 0.35);
    cairo_rectangle(context, x, row_y, width, header_height);
    cairo_fill(context);
    cairo_set_source_rgb(context, 1, 1, 1);
    font(context, body_size, true);
    const std::array<std::string, 3> headings{"Place", "Services", "Supplies"};
    double column_x = x;
    for (std::size_t column = 0; column < headings.size(); ++column) {
        draw_text(context, headings[column], column_x + row_padding, row_y + 16,
                  widths[column] - 2 * row_padding, body_size);
        column_x += widths[column];
    }
    row_y += header_height;

    font(context, body_size);
    for (const auto& facility : facilities) {
        const auto row = layout_row(context, facility, widths);
        const auto height = row.height();
        cairo_set_source_rgb(context, 0.93, 0.97, 0.98);
        cairo_rectangle(context, x, row_y, width, height);
        cairo_fill(context);
        cairo_set_source_rgb(context, 0.11, 0.17, 0.23);
        column_x = x;
        for (std::size_t column = 0; column < row.lines.size(); ++column) {
            double baseline = row_y + row_padding + body_size;
            for (const auto& line : row.lines[column]) {
                draw_text(context, line, column_x + row_padding, baseline,
                          widths[column] - 2 * row_padding, body_size);
                baseline += line_height;
            }
            column_x += widths[column];
        }
        row_y += height;
        cairo_set_source_rgb(context, 0.77, 0.84, 0.88);
        cairo_set_line_width(context, 0.5);
        cairo_move_to(context, x, row_y);
        cairo_line_to(context, x + width, row_y);
        cairo_stroke(context);
    }
    cairo_restore(context);
    return row_y - y;
}

} // namespace chart
