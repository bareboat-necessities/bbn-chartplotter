/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "pdf/pdf_symbols.hpp"
#include "portrayal/chart1_instructions.hpp"
#include "portrayal/portrayal.hpp"
#include "portrayal/portrayal_bundle.hpp"

#include <librsvg/rsvg.h>
#include <glib.h>

#include <algorithm>
#include <bit>
#include <charconv>
#include <stdexcept>
#include <string_view>

namespace chart {
namespace {

using Svg = std::unique_ptr<RsvgHandle, decltype(&g_object_unref)>;

std::uint64_t uv_key(float u, float v) {
    return (static_cast<std::uint64_t>(std::bit_cast<std::uint32_t>(u)) << 32) |
           std::bit_cast<std::uint32_t>(v);
}

bool contains(const AtlasSymbol& atlas, const SymbolInstance& instance) {
    return atlas.u0 <= instance.u0 && atlas.v0 <= instance.v0 &&
           atlas.u1 >= instance.u1 && atlas.v1 >= instance.v1;
}

bool is_chart_text(std::string_view name) {
    return name.starts_with("$G_") || name.starts_with("$M_");
}

void draw_text(cairo_t* context, std::string_view name, const AtlasSymbol& glyph,
               const PaletteColors& colors) {
    unsigned code{};
    const auto end = name.data() + name.size();
    const auto parsed = std::from_chars(name.data() + 3, end, code);
    if (parsed.ec != std::errc{} || parsed.ptr != end || !chart1_glyph_supported(code)) {
        throw std::runtime_error("Invalid Chart 1 PDF glyph " + std::string(name));
    }
    set_chart1_font(context, portrayal_pixels_per_mm);
    const auto color = colors.color(name.starts_with("$M_") ? "CHMGD" : "CHBLK");
    cairo_set_source_rgb(context, (color & 0xffU) / 255.0, ((color >> 8U) & 0xffU) / 255.0,
                         ((color >> 16U) & 0xffU) / 255.0);
    cairo_move_to(context, glyph.anchor_x, glyph.anchor_y);
    char text[7]{};
    g_unichar_to_utf8(code, text);
    cairo_show_text(context, text);
}

[[noreturn]] void svg_error(std::string_view name, GError* error) {
    const std::unique_ptr<GError, decltype(&g_error_free)> info(error, &g_error_free);
    throw std::runtime_error("Cannot draw PDF symbol " + std::string(name) + ": " +
                             (info ? info->message : "unknown librsvg error"));
}

struct Entry {
    std::string_view name;
    AtlasSymbol atlas;
    Svg svg{nullptr, &g_object_unref};
    RsvgRectangle viewport{};
};

void draw_svg(cairo_t* context, Entry& entry, const CatalogueSymbols& bundle) {
    GError* error = nullptr;
    if (!entry.svg) {
        const auto& document = bundle.svg.at(std::string(entry.name));
        entry.svg.reset(rsvg_handle_new_from_data(reinterpret_cast<const guint8*>(document.data()),
                                                   document.size(), &error));
        if (!entry.svg ||
            !rsvg_handle_set_stylesheet(entry.svg.get(), reinterpret_cast<const guint8*>(bundle.stylesheet.data()),
                                       bundle.stylesheet.size(), &error)) {
            svg_error(entry.name, error);
        }
        RsvgLength width{};
        RsvgLength height{};
        rsvg_handle_get_intrinsic_dimensions(entry.svg.get(), nullptr, &width, nullptr, &height,
                                             nullptr, nullptr);
        // The same physical viewport as the GPU atlas, minus its transparent raster padding.
        entry.viewport = {0, 0, width.length * portrayal_pixels_per_mm, height.length * portrayal_pixels_per_mm};
    }
    if (!rsvg_handle_render_document(entry.svg.get(), context, &entry.viewport, &error)) {
        svg_error(entry.name, error);
    }
}

} // namespace

struct PdfSymbols::Assets {
    explicit Assets(const PortrayalAtlas& atlas)
        : catalogue(load_catalogue_symbols(atlas.catalogue, atlas.palette)), colors(atlas.colors) {
        entries.reserve(atlas.symbols.size());
        exact.reserve(atlas.symbols.size());
        for (const auto& [name, placement] : atlas.symbols) {
            exact.emplace(uv_key(placement.u0, placement.v0), entries.size());
            entries.push_back({name, placement});
        }
    }

    Entry& find(const SymbolInstance& instance) {
        const auto direct = exact.find(uv_key(instance.u0, instance.v0));
        if (direct != exact.end() && contains(entries[direct->second].atlas, instance)) {
            return entries[direct->second];
        }
        // Area pattern symbols can use a cropped portion of the atlas entry.
        const auto cropped = std::ranges::find_if(entries, [&](const Entry& entry) {
            return contains(entry.atlas, instance);
        });
        if (cropped == entries.end()) {
            throw std::runtime_error("PDF symbol has no matching IHO atlas entry");
        }
        return *cropped;
    }

    CatalogueSymbols catalogue;
    const PaletteColors& colors;
    std::vector<Entry> entries;
    std::unordered_map<std::uint64_t, std::size_t> exact;
};

PdfSymbols::PdfSymbols(const PortrayalAtlas& atlas) : assets_(std::make_unique<Assets>(atlas)) {}
PdfSymbols::~PdfSymbols() = default;

void PdfSymbols::draw(cairo_t* context, const SymbolInstance& instance) {
    auto& entry = assets_->find(instance);
    const auto& atlas = entry.atlas;
    const auto pixels_per_u = atlas.width / (atlas.u1 - atlas.u0);
    const auto pixels_per_v = atlas.height / (atlas.v1 - atlas.v0);
    const auto crop_width = (instance.u1 - instance.u0) * pixels_per_u;
    const auto crop_height = (instance.v1 - instance.v0) * pixels_per_v;
    if (!(crop_width > 0) || !(crop_height > 0)) {
        throw std::runtime_error("PDF symbol has an empty atlas crop");
    }

    cairo_save(context);
    cairo_rectangle(context, 0, 0, instance.width, instance.height);
    cairo_clip(context);
    cairo_scale(context, instance.width / crop_width, instance.height / crop_height);
    cairo_translate(context, -(instance.u0 - atlas.u0) * pixels_per_u,
                     -(instance.v0 - atlas.v0) * pixels_per_v);
    if (is_chart_text(entry.name)) {
        draw_text(context, entry.name, atlas, assets_->colors);
    } else {
        draw_svg(context, entry, assets_->catalogue);
    }
    cairo_restore(context);
}

} // namespace chart
