/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "enc/basic_enc/symbols.hpp"
#include "portrayal/chart1_instructions.hpp"
#include "portrayal/portrayal_bundle.hpp"

#include <cairo.h>
#include <openssl/evp.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <stdexcept>
#include <utility>

namespace chart {

namespace {

// The same density as the catalogue atlas, which suits the shader's filter.
constexpr double density = portrayal_raster_pixels_per_mm / double{portrayal_pixels_per_mm};
constexpr int margin = 2; // Transparent texels around the ink.
constexpr int atlasWidth = 2048;
constexpr int maximumAtlasHeight = 8192;

using Surface = std::unique_ptr<cairo_surface_t, decltype(&cairo_surface_destroy)>;
using Context = std::unique_ptr<cairo_t, decltype(&cairo_destroy)>;

void check(cairo_status_t status) {
    if (status != CAIRO_STATUS_SUCCESS) {
        throw std::runtime_error(std::string("Cannot draw the built-in chart symbols: ") + cairo_status_to_string(status));
    }
}

struct Mask {
    int width{}, height{};
    std::vector<std::uint8_t> alpha;
    BasicSymbols::Part part;
    char32_t code{}; // Zero for a symbol.
    std::string name;
};

Mask drawMask(const basic_enc_detail::SymbolDrawing& drawing) {
    const auto paint = [&](cairo_surface_t* surface, double x, double y) {
        const Context context(cairo_create(surface), cairo_destroy);
        cairo_translate(context.get(), x, y);
        cairo_scale(context.get(), density, -density);
        cairo_set_source_rgba(context.get(), 1, 1, 1, 1);
        cairo_set_line_cap(context.get(), CAIRO_LINE_CAP_ROUND);
        cairo_set_line_join(context.get(), CAIRO_LINE_JOIN_ROUND);
        drawing.paint(context.get());
        check(cairo_status(context.get()));
    };
    const Surface record(cairo_recording_surface_create(CAIRO_CONTENT_ALPHA, nullptr), cairo_surface_destroy);
    paint(record.get(), 0, 0);
    double x, y, width, height;
    cairo_recording_surface_ink_extents(record.get(), &x, &y, &width, &height);
    check(cairo_surface_status(record.get()));
    if (!(width > 0 && height > 0)) throw std::logic_error("A built-in chart symbol is empty: " + drawing.name);

    const auto left = static_cast<int>(std::floor(x)) - margin, top = static_cast<int>(std::floor(y)) - margin;
    Mask mask{.width = static_cast<int>(std::ceil(x + width)) + margin - left,
              .height = static_cast<int>(std::ceil(y + height)) + margin - top, .alpha = {}, .part = {}, .name = drawing.name};
    const Surface image(cairo_image_surface_create(CAIRO_FORMAT_A8, mask.width, mask.height), cairo_surface_destroy);
    paint(image.get(), -left, -top);
    cairo_surface_flush(image.get());
    check(cairo_surface_status(image.get()));
    const auto* pixels = cairo_image_surface_get_data(image.get());
    const auto stride = cairo_image_surface_get_stride(image.get());
    mask.alpha.reserve(static_cast<std::size_t>(mask.width) * mask.height);
    for (int row = 0; row < mask.height; ++row) {
        mask.alpha.insert(mask.alpha.end(), pixels + row * stride, pixels + row * stride + mask.width);
    }
    mask.part = {{mask.width / density, mask.height / density}, {-left / density, -top / density}};
    return mask;
}

std::vector<Mask> drawMasks() {
    std::vector<Mask> masks;
    for (const auto& drawing : basic_enc_detail::symbolDrawings()) masks.push_back(drawMask(drawing));
    for (auto& glyph : make_chart1_glyphs(portrayal_raster_pixels_per_mm, 0xFFFFFF, 0xFFFFFF)) {
        if (glyph.magenta) continue;
        const double texel = 1 / (density * glyph.raster_scale);
        Mask mask{.width = glyph.width, .height = glyph.height, .alpha = {},
                  .part = {{glyph.width * texel, glyph.height * texel}, {glyph.baseline_x * texel, glyph.baseline_y * texel},
                           0, 0, 0, 0, glyph.advance * texel}, .code = glyph.code, .name = {}};
        mask.alpha.reserve(glyph.rgba.size() / 4);
        for (std::size_t i = 3; i < glyph.rgba.size(); i += 4) mask.alpha.push_back(glyph.rgba[i]);
        masks.push_back(std::move(mask));
    }
    return masks;
}

} // namespace

BasicSymbols::BasicSymbols() {
    auto masks = drawMasks();
    std::ranges::sort(masks, [](const Mask& a, const Mask& b) {
        return std::tie(b.height, a.code, a.name) < std::tie(a.height, b.code, b.name);
    });
    struct Shelf { int y, height, used; };
    std::vector<Shelf> shelves;
    std::vector<Point> places;
    int height = 0;
    for (const auto& mask : masks) {
        if (mask.width > atlasWidth) throw std::logic_error("A built-in chart symbol is too wide");
        auto shelf = std::ranges::find_if(shelves, [&](const Shelf& s) {
            return mask.height <= s.height && s.used + mask.width <= atlasWidth;
        });
        if (shelf == shelves.end()) {
            shelf = shelves.insert(shelves.end(), {height, mask.height, 0});
            height += mask.height;
        }
        places.push_back({static_cast<double>(shelf->used), static_cast<double>(shelf->y)});
        shelf->used += mask.width;
    }
    if (height > maximumAtlasHeight) throw std::logic_error("The built-in chart symbols need too large an atlas");

    SymbolAtlas atlas;
    atlas.basic = true;
    atlas.background = color(218, 226, 226);
    atlas.width = atlasWidth;
    atlas.height = static_cast<std::uint32_t>(height);
    atlas.opacity.resize(std::size_t{atlasWidth} * height);
    std::string layout;
    for (std::size_t i = 0; i < masks.size(); ++i) {
        auto& mask = masks[i];
        const auto x = static_cast<int>(places[i].x), y = static_cast<int>(places[i].y);
        for (int row = 0; row < mask.height; ++row) {
            std::copy_n(mask.alpha.begin() + std::ptrdiff_t{row} * mask.width, mask.width,
                        atlas.opacity.begin() + (std::ptrdiff_t{y} + row) * atlasWidth + x);
        }
        auto& part = mask.part;
        part.u0 = static_cast<float>(x) / atlasWidth;
        part.v0 = static_cast<float>(y) / static_cast<float>(height);
        part.u1 = static_cast<float>(x + mask.width) / atlasWidth;
        part.v1 = static_cast<float>(y + mask.height) / static_cast<float>(height);
        layout += std::format("{} {} {} {} {} {} {:.4f} {:.4f} {:.4f}\n", static_cast<std::uint32_t>(mask.code), mask.name,
                              x, y, mask.width, mask.height, part.anchor.x, part.anchor.y, part.advance);
        if (mask.code) glyphs_.emplace(mask.code, part);
        else if (!parts_.emplace(mask.name, part).second) {
            throw std::logic_error("Two built-in chart symbols have the name " + mask.name);
        }
    }
    std::array<unsigned char, EVP_MAX_MD_SIZE> digest{};
    unsigned digestSize = 0;
    if (EVP_Digest(layout.data(), layout.size(), digest.data(), &digestSize, EVP_sha256(), nullptr) != 1) {
        throw std::runtime_error("Cannot hash the layout of the built-in chart symbols");
    }
    atlas.layout = "basic-";
    for (unsigned i = 0; i < 8; ++i) atlas.layout += std::format("{:02x}", digest[i]);
    atlas_ = std::make_shared<const SymbolAtlas>(std::move(atlas));
}

const BasicSymbols& BasicSymbols::get() {
    static const BasicSymbols symbols;
    return symbols;
}

const BasicSymbols::Part& BasicSymbols::part(std::string_view name) const {
    const auto found = parts_.find(name);
    if (found == parts_.end()) throw std::logic_error("Unknown built-in chart symbol: " + std::string(name));
    return found->second;
}

const BasicSymbols::Part& BasicSymbols::glyph(char32_t code) const {
    const auto found = glyphs_.find(code);
    return found == glyphs_.end() ? glyphs_.at(U'?') : found->second;
}

std::string BasicSymbols::configuration() const {
    return "basic-depth-v4-" + atlas_->layout;
}

} // namespace chart
