/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "platform/files.hpp"
#include "pdf/pdf_export.hpp"
#include "pdf/chart_reference_services.hpp"
#include "pdf/pdf_caution_notes.hpp"
#include "pdf/pdf_chart_furniture.hpp"
#include "pdf/pdf_graticule.hpp"
#include "pdf/pdf_isogonic.hpp"
#include "pdf/pdf_symbols.hpp"
#include "pdf/pdf_tide_tables.hpp"
#include "portrayal/scene.hpp"

#include <cairo-pdf.h>
#include <cairo.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <stdexcept>
#include <string>
#include <system_error>
#ifndef _WIN32
#include <unistd.h>
#endif

namespace chart {
namespace {

constexpr double points_per_display_pixel = 72.0 / 96.0;
constexpr double metres_per_point = 0.0254 / 72.0;
constexpr double longest_page_side = 1275.0;
constexpr double shortest_page_side = 144.0;
constexpr double maximum_pdf_page_side = 14'400.0;
constexpr double margin = 18.0;

class PdfFile {
public:
    explicit PdfFile(const std::filesystem::path& destination) {
        auto pattern = destination.string() + ".XXXXXX";
        const auto descriptor = chart::platform::mkstemp(pattern.data());
        if (descriptor < 0) {
            throw std::system_error(errno, std::generic_category(), "Create PDF " + destination.string());
        }
        temporary_ = std::move(pattern);
        file_ = fdopen(descriptor, "wb");
        if (!file_) {
            const auto error = errno;
            chart::platform::close(descriptor);
            remove_temporary();
            throw std::system_error(error, std::generic_category(), "Open PDF " + destination.string());
        }
    }

    ~PdfFile() {
        if (file_) {
            std::fclose(file_);
        }
        remove_temporary();
    }

    PdfFile(const PdfFile&) = delete;
    PdfFile& operator=(const PdfFile&) = delete;

    static cairo_status_t write(void* file, const unsigned char* bytes, unsigned count) {
        const auto written = std::fwrite(bytes, 1, count, static_cast<PdfFile*>(file)->file_);
        return written == count ? CAIRO_STATUS_SUCCESS : CAIRO_STATUS_WRITE_ERROR;
    }

    void publish(const std::filesystem::path& destination) {
        const int result = std::fclose(file_);
        file_ = nullptr;
        if (result != 0) {
            throw std::system_error(errno, std::generic_category(), "Write PDF " + destination.string());
        }
        std::filesystem::rename(temporary_, destination);
    }

private:
    void remove_temporary() const noexcept {
        std::error_code ignored;
        std::filesystem::remove(temporary_, ignored);
    }

    std::filesystem::path temporary_;
    std::FILE* file_{};
};

void check_cairo(cairo_status_t status) {
    if (status != CAIRO_STATUS_SUCCESS) {
        throw std::runtime_error(std::string("Generate vector PDF: ") + cairo_status_to_string(status));
    }
}

struct Page {
    double width;
    double height;
    double scale;
    double origin_x;
    double origin_y;

    double x(double world_x) const { return origin_x + world_x * scale; }
    double y(double world_y) const { return origin_y - world_y * scale; }
};

Page fit_page(const ChartBounds& bounds, double scale_denominator) {
    const auto width = static_cast<double>(bounds.max_x) - bounds.min_x;
    const auto height = static_cast<double>(bounds.max_y) - bounds.min_y;
    if (!std::isfinite(width) || !std::isfinite(height) || width <= 0 || height <= 0) {
        throw std::runtime_error("Cannot export a chart with invalid bounds");
    }
    const double scale = scale_denominator == 0
        ? (longest_page_side - 2.0 * margin) / std::max(width, height)
        : 1.0 / (scale_denominator * metres_per_point);
    const auto page_width = std::max(shortest_page_side, width * scale + 2.0 * margin);
    const auto page_height = std::max(shortest_page_side, height * scale + 2.0 * margin);
    if (!(scale > 0) || page_width > maximum_pdf_page_side || page_height > maximum_pdf_page_side) {
        throw std::invalid_argument("PDF page scale is outside the supported range");
    }
    const auto center_x = static_cast<double>(bounds.min_x) + width / 2.0;
    const auto center_y = static_cast<double>(bounds.min_y) + height / 2.0;
    return {page_width, page_height, scale, page_width / 2.0 - center_x * scale,
            page_height / 2.0 + center_y * scale};
}

double symbol_scale(const SymbolInstance& instance, const Page& page, double scale_denominator) {
    if (instance.max_scale > 0.0F && scale_denominator > instance.max_scale) {
        return 0.0;
    }
    const auto world_scale = std::abs(instance.world_units_per_pixel) * page.scale;
    if (instance.world_units_per_pixel == 0.0F) {
        return points_per_display_pixel;
    }
    return instance.world_units_per_pixel < 0.0F ? std::min(world_scale, points_per_display_pixel)
                                                   : world_scale;
}

void extend_page_for_symbols(Page& page, const std::vector<SymbolInstance>& instances) {
    const auto scale_denominator = 1.0 / (page.scale * metres_per_point);
    double left = 0.0;
    double top = 0.0;
    double right = page.width;
    double bottom = page.height;
    for (const auto& instance : instances) {
        const auto scale = symbol_scale(instance, page, scale_denominator);
        if (scale == 0.0 || instance.clip_triangle != SymbolClipTriangle{}) {
            continue;
        }
        const auto x = page.x(instance.x);
        const auto y = page.y(instance.y);
        const auto cosine = std::cos(instance.rotation);
        const auto sine = std::sin(instance.rotation);
        const std::array offsets_x{-instance.anchor_x, instance.width - instance.anchor_x};
        const std::array offsets_y{-instance.anchor_y, instance.height - instance.anchor_y};
        for (const auto dx : offsets_x) {
            for (const auto dy : offsets_y) {
                const auto px = x + (cosine * dx - sine * dy) * scale;
                const auto py = y + (sine * dx + cosine * dy) * scale;
                left = std::min(left, px);
                top = std::min(top, py);
                right = std::max(right, px);
                bottom = std::max(bottom, py);
            }
        }
    }
    // Preserve the requested chart scale and the original margins unless a
    // visible symbol would overhang the page.
    constexpr double overhang_margin = 2.0;
    page.origin_x -= left < 0.0 ? left - overhang_margin : 0.0;
    page.origin_y -= top < 0.0 ? top - overhang_margin : 0.0;
    page.width = right - left + overhang_margin * ((left < 0.0) + (right > page.width));
    page.height = bottom - top + overhang_margin * ((top < 0.0) + (bottom > page.height));
    if (page.width > maximum_pdf_page_side || page.height > maximum_pdf_page_side) {
        throw std::invalid_argument("PDF page scale with visible symbols is outside the supported range");
    }
}

void set_color(cairo_t* context, std::uint32_t rgba_color) {
    const auto channel = [rgba_color](unsigned int shift) {
        return static_cast<double>((rgba_color >> shift) & 0xffU) / 255.0;
    };
    cairo_set_source_rgba(context, channel(0), channel(8), channel(16), channel(24));
}

void draw_triangles(cairo_t* context, const Page& page, const std::vector<ChartVertex>& vertices) {
    const auto scale_denominator = 1.0 / (page.scale * metres_per_point);
    for (std::size_t index = 0; index < vertices.size();) {
        const auto color = vertices[index].color;
        set_color(context, color);
        do {
            const auto& a = vertices[index];
            const auto& b = vertices[index + 1];
            const auto& c = vertices[index + 2];
            index += 3;
            if (a.max_scale > 0 && scale_denominator > a.max_scale) continue;
            const auto winding = (static_cast<double>(b.x) - a.x) * (static_cast<double>(c.y) - a.y) -
                                 (static_cast<double>(b.y) - a.y) * (static_cast<double>(c.x) - a.x);
            const auto& second = winding < 0 ? c : b;
            const auto& third = winding < 0 ? b : c;
            cairo_move_to(context, page.x(a.x), page.y(a.y));
            cairo_line_to(context, page.x(second.x), page.y(second.y));
            cairo_line_to(context, page.x(third.x), page.y(third.y));
            cairo_close_path(context);
        } while (index < vertices.size() && vertices[index].color == color);
        // Combine adjacent faces to avoid hairline seams along shared triangle edges.
        cairo_fill(context);
    }
}

void draw_lines(cairo_t* context, const Page& page, const std::vector<ChartVertex>& vertices) {
    const auto scale_denominator = 1.0 / (page.scale * metres_per_point);
    cairo_set_line_width(context, points_per_display_pixel);
    for (std::size_t index = 0; index < vertices.size();) {
        const auto color = vertices[index].color;
        set_color(context, color);
        do {
            const auto& a = vertices[index];
            const auto& b = vertices[index + 1];
            index += 2;
            if (a.max_scale > 0 && scale_denominator > a.max_scale) continue;
            cairo_move_to(context, page.x(a.x), page.y(a.y));
            cairo_line_to(context, page.x(b.x), page.y(b.y));
        } while (index < vertices.size() && vertices[index].color == color);
        cairo_stroke(context);
    }
}

void draw_symbols(cairo_t* context, const Page& page, const std::vector<SymbolInstance>& instances,
                  const PortrayalAtlas& atlas) {
    if (instances.empty()) {
        return;
    }
    PdfSymbols symbols(atlas);
    const double scale_denominator = 1.0 / (page.scale * metres_per_point);
    for (std::size_t index = 0; index < instances.size();) {
        const auto& instance = instances[index++];
        const auto scale = symbol_scale(instance, page, scale_denominator);
        if (scale == 0.0) {
            continue;
        }
        cairo_save(context);
        cairo_translate(context, page.x(instance.x), page.y(instance.y));
        cairo_rotate(context, instance.rotation);
        cairo_scale(context, scale, scale);
        cairo_translate(context, -instance.anchor_x, -instance.anchor_y);
        if (instance.clip_triangle != SymbolClipTriangle{}) {
            const auto append_clip = [context, &instance](const SymbolClipTriangle& triangle) {
                const double dx = instance.width / symbol_clip_extent;
                const double dy = instance.height / symbol_clip_extent;
                cairo_move_to(context, triangle[0] * dx, triangle[1] * dy);
                cairo_line_to(context, triangle[2] * dx, triangle[3] * dy);
                cairo_line_to(context, triangle[4] * dx, triangle[5] * dy);
                cairo_close_path(context);
            };
            append_clip(instance.clip_triangle);
            // Union the tile's triangles before drawing its SVG to avoid internal seams.
            while (index < instances.size()) {
                const auto& next = instances[index];
                if (next.clip_triangle == SymbolClipTriangle{} || next.x != instance.x || next.y != instance.y ||
                    next.u0 != instance.u0 || next.v0 != instance.v0 ||
                    next.world_units_per_pixel != instance.world_units_per_pixel) {
                    break;
                }
                append_clip(next.clip_triangle);
                ++index;
            }
            cairo_clip(context);
        }
        symbols.draw(context, instance);
        cairo_restore(context);
    }
}

void next_page(cairo_t* context, double width, double height) {
    cairo_show_page(context);
    cairo_pdf_surface_set_size(cairo_get_target(context), width, height);
}

void draw_paper_tables(cairo_t* context, const PdfPaperLayout& paper, const RenderScene& scene) {
    if (paper.tides) {
        const auto pages = pdf_tide_table_page_count(*paper.tides);
        for (std::size_t page = 0; page < pages; ++page) {
            next_page(context, pdf_tide_table_width, pdf_tide_table_height);
            draw_pdf_tide_table_page(context, *paper.tides, page);
        }
    }
    constexpr double inset = 30;
    constexpr double width = pdf_tide_table_width - 2 * inset;
    constexpr double height = pdf_tide_table_height - 2 * inset;
    auto facilities = paper.marinas;
    while (!facilities.empty()) {
        std::size_t count = 1;
        while (count < facilities.size() &&
               pdf_marina_facilities_height(context, facilities.first(count + 1), width) <= height) {
            ++count;
        }
        const auto rows = facilities.first(count);
        const auto rows_height = pdf_marina_facilities_height(context, rows, width);
        next_page(context, pdf_tide_table_width, std::max(pdf_tide_table_height, rows_height + 2 * inset));
        draw_pdf_marina_facilities(context, rows, inset, inset, width);
        facilities = facilities.subspan(count);
    }
    if (paper.source_notes) {
        const auto notes = read_pdf_caution_notes(scene.features, scene.origin);
        for (const auto& caution : layout_pdf_caution_notes(context, notes)) {
            next_page(context, pdf_caution_page_width, pdf_caution_page_height);
            draw_pdf_caution_page(context, caution);
        }
    }
}

template <typename Draw>
void write_pdf(const std::filesystem::path& destination, double width, double height,
               std::string_view title, Draw draw) {
    PdfFile file(destination);
    {
        using Surface = std::unique_ptr<cairo_surface_t, decltype(&cairo_surface_destroy)>;
        using Context = std::unique_ptr<cairo_t, decltype(&cairo_destroy)>;
        const Surface surface(cairo_pdf_surface_create_for_stream(PdfFile::write, &file, width, height),
                              &cairo_surface_destroy);
        check_cairo(cairo_surface_status(surface.get()));
        const std::string document_title(title);
        cairo_pdf_surface_set_metadata(surface.get(), CAIRO_PDF_METADATA_TITLE, document_title.c_str());
        cairo_pdf_surface_set_metadata(surface.get(), CAIRO_PDF_METADATA_CREATOR, "BBN Chartplotter");
        const Context context(cairo_create(surface.get()), &cairo_destroy);
        check_cairo(cairo_status(context.get()));

        draw(context.get());
        cairo_show_page(context.get());
        check_cairo(cairo_status(context.get()));
        cairo_surface_finish(surface.get());
        check_cairo(cairo_surface_status(surface.get()));
    }
    file.publish(destination);
}

} // namespace

void export_pdf(const std::filesystem::path& destination, const RenderScene& scene,
                const PortrayalAtlas& atlas, std::string_view title, double scale_denominator,
                const PdfPaperLayout* paper, bool graticule) {
    if (scene.triangles.size() % 3 != 0 || scene.lines.size() % 2 != 0) {
        throw std::runtime_error("Cannot export an incomplete chart geometry batch");
    }
    auto page = fit_page(scene.bounds, scale_denominator);
    extend_page_for_symbols(page, scene.symbols);
    const bool framed = paper || graticule;
    const double padding = framed ? pdf_graticule_margin : 0;
    page.origin_x += padding;
    page.origin_y += padding;
    const double chart_width = page.width + 2 * padding;
    const double width = chart_width + (paper ? pdf_furniture_sidebar_width : 0);
    const double height = std::max(page.height + 2 * padding, paper ? pdf_furniture_minimum_height : 0);
    if (width > maximum_pdf_page_side || height > maximum_pdf_page_side) {
        throw std::invalid_argument("PDF page scale with chart furniture is outside the supported range");
    }
    const PdfGraticuleFrame grid{page.x(scene.bounds.min_x), page.y(scene.bounds.max_y),
                                page.x(scene.bounds.max_x), page.y(scene.bounds.min_y),
                                page.origin_x, page.origin_y, page.scale};
    write_pdf(destination, width, height, title, [&](cairo_t* context) {
        if (framed) {
            cairo_save(context);
            cairo_rectangle(context, padding, padding, page.width, page.height);
            cairo_clip(context);
        }
        set_color(context, scene.background);
        if (framed) {
            cairo_rectangle(context, grid.left, grid.top, grid.right - grid.left, grid.bottom - grid.top);
            cairo_fill(context);
        } else {
            cairo_paint(context);
        }
        draw_triangles(context, page, scene.triangles);
        if (graticule) draw_pdf_graticule(context, scene.origin, grid, false);
        draw_lines(context, page, scene.lines);
        if (paper) {
            draw_pdf_isogonics(context, scene.features, page.scale, page.origin_x, page.origin_y,
                               grid.left, grid.top, grid.right - grid.left, grid.bottom - grid.top);
        }
        draw_symbols(context, page, scene.symbols, atlas);
        if (framed) cairo_restore(context);
        if (graticule) draw_pdf_graticule(context, scene.origin, grid, true);
        if (paper) {
            draw_pdf_chart_furniture(context, chart_width, page.scale, title, paper->cells, paper->magnetic_point);
            draw_paper_tables(context, *paper, scene);
        }
    });
}

void export_pdf_furniture_reference(const std::filesystem::path& destination) {
    write_pdf(destination, pdf_furniture_reference_width, pdf_furniture_reference_height,
              "U.S. Chart No. 1 | Compass rose and chart datums", draw_pdf_furniture_reference);
}

} // namespace chart
