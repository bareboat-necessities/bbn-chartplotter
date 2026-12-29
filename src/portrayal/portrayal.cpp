/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "platform/files.hpp"
#include "portrayal/portrayal.hpp"
#include "downloader/downloads.hpp"
#include "portrayal/chart1_instructions.hpp"
#include "portrayal/community_symbols.hpp"
#include "portrayal/portrayal_bundle.hpp"
#include "cache/cache_file.hpp"
#include "util/zstd_codec.hpp"

#include <archive.h>
#include <archive_entry.h>
#include <cairo.h>
#include <librsvg/rsvg.h>
#include <openssl/evp.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cerrno>
#include <cmath>
#include <fstream>
#include <iostream>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <stdexcept>
#include <system_error>

#include <sys/stat.h>
#ifndef _WIN32
#include <unistd.h>
#endif

namespace chart {
namespace {

constexpr int atlas_width = 2048;
constexpr int atlas_height_limit = 4096;
constexpr int gutter = 2;
constexpr std::size_t pixel_limit = atlas_width * atlas_height_limit * 4U;
constexpr std::size_t archive_limit = 4U * 1024U * 1024U;
constexpr std::size_t sha256_bytes = 32;
constexpr std::size_t official_symbol_count = 725;
constexpr std::size_t supplemental_symbol_count = 7 + communitySymbols.size();
constexpr std::size_t atlas_entry_count = official_symbol_count + supplemental_symbol_count + chart1_glyph_count;
constexpr std::string_view bundle_name = "Signed101_PC_2.1.0.zip";
constexpr std::string_view inner_archive = "S-101/CATALOGUES/101_PC_2.1.0.zip";
constexpr std::string_view catalogue_prefix = "S-101_Portrayal-Catalogue-2.1.0/PortrayalCatalog/";
// All 1,038 PortrayalCatalog files in this official release source are
// byte-identical to the files in the pinned registry bundle.
constexpr std::string_view source_commit = "05063500e898544c90078ab78a61efc72b7e62f3";
constexpr std::string_view source_archive_sha256 = "dba87e1a54bebf2d23bdeca7db0601416cf5978faefef57c87bb5b16b9604112";
// Bump when the prepared catalogue layout changes.
constexpr std::string_view prepared_version = "s101-2.1.0-prepared-v1";
constexpr std::size_t prepared_limit = 64U * 1024U * 1024U;
constexpr std::array<ChartPalette, 3> all_palettes{ChartPalette::day, ChartPalette::dusk, ChartPalette::night};

using Bytes = std::vector<std::uint8_t>;
using Entries = std::unordered_map<std::string, std::string>;
using Archive = std::unique_ptr<archive, decltype(&archive_read_free)>;
using Svg = std::unique_ptr<RsvgHandle, decltype(&g_object_unref)>;
using Surface = std::unique_ptr<cairo_surface_t, decltype(&cairo_surface_destroy)>;
using Cairo = std::unique_ptr<cairo_t, decltype(&cairo_destroy)>;

Bytes read_bytes(const std::filesystem::path& path, std::size_t limit) {
    const auto size = std::filesystem::file_size(path);
    if (size > limit) {
        throw std::runtime_error("File exceeds size limit: " + path.string());
    }
    Bytes content(static_cast<std::size_t>(size));
    std::ifstream file(path, std::ios::binary);
    file.read(reinterpret_cast<char*>(content.data()), static_cast<std::streamsize>(size));
    if (!file || file.peek() != std::char_traits<char>::eof()) {
        throw std::runtime_error("Cannot read file: " + path.string());
    }
    return content;
}

std::array<std::uint8_t, sha256_bytes> sha256(std::span<const std::uint8_t> bytes) {
    std::array<std::uint8_t, sha256_bytes> digest{};
    unsigned int size = 0;
    if (EVP_Digest(bytes.data(), bytes.size(), digest.data(), &size, EVP_sha256(), nullptr) != 1 ||
        size != digest.size()) {
        throw std::runtime_error("Cannot compute SHA-256");
    }
    return digest;
}

std::string hex_digest(std::span<const std::uint8_t> digest) {
    constexpr std::string_view hex = "0123456789abcdef";
    std::string actual;
    actual.reserve(digest.size() * 2U);
    for (const auto value : digest) {
        actual += hex[value >> 4U];
        actual += hex[value & 15U];
    }
    return actual;
}

Bytes verified_archive(const std::filesystem::path& path) {
    auto bytes = read_bytes(path, archive_limit);
    const auto digest = hex_digest(sha256(bytes));
    if (digest != portrayal_catalogue_sha256 && digest != source_archive_sha256) {
        throw std::runtime_error("IHO S-101 catalogue SHA-256 mismatch: " + path.string());
    }
    return bytes;
}

template <typename Select>
Entries read_zip(std::span<const std::uint8_t> bytes, Select select, std::string_view source_prefix = {}) {
    Archive file(archive_read_new(), &archive_read_free);
    if (!file || archive_read_support_format_zip(file.get()) != ARCHIVE_OK ||
        archive_read_open_memory(file.get(), bytes.data(), bytes.size()) != ARCHIVE_OK) {
        throw std::runtime_error("Cannot open IHO catalogue ZIP");
    }

    Entries files;
    std::size_t expanded = 0;
    archive_entry* entry = nullptr;
    for (;;) {
        const auto status = archive_read_next_header(file.get(), &entry);
        if (status == ARCHIVE_EOF) {
            break;
        }
        if (status != ARCHIVE_OK) {
            throw std::runtime_error("Cannot read IHO catalogue ZIP directory");
        }
        const auto* path = archive_entry_pathname(entry);
        if (archive_entry_filetype(entry) != AE_IFREG || path == nullptr) {
            continue;
        }
        std::string name(path);
        std::ranges::replace(name, '\\', '/');
        if (!source_prefix.empty()) {
            if (!name.starts_with(source_prefix)) continue;
            name.replace(0, source_prefix.size(), catalogue_prefix);
        }
        if (!select(name)) {
            continue;
        }

        const auto size = archive_entry_size(entry);
        if (size <= 0 || static_cast<std::size_t>(size) > archive_limit - expanded) {
            throw std::runtime_error("Invalid entry size in IHO catalogue ZIP: " + name);
        }
        std::string content(static_cast<std::size_t>(size), '\0');
        for (std::size_t consumed = 0; consumed < content.size();) {
            const auto count = archive_read_data(file.get(), content.data() + consumed,
                                                 content.size() - consumed);
            if (count <= 0) {
                throw std::runtime_error("Cannot read IHO catalogue ZIP entry: " + name);
            }
            consumed += static_cast<std::size_t>(count);
        }
        expanded += content.size();
        if (!files.emplace(std::move(name), std::move(content)).second) {
            throw std::runtime_error("Duplicate file in IHO catalogue ZIP");
        }
    }
    return files;
}

template <typename Select>
Entries read_catalogue(std::span<const std::uint8_t> bytes, Select select) {
    const auto outer = read_zip(bytes, [](auto name) { return name == inner_archive; });
    const auto iterator = outer.find(std::string(inner_archive));
    if (iterator == outer.end()) {
        const auto source_prefix = "S-101_Portrayal-Catalogue-" + std::string(source_commit) + "/PortrayalCatalog/";
        auto files = read_zip(bytes, select, source_prefix);
        if (files.empty()) throw std::runtime_error("Verified IHO ZIP lacks its portrayal catalogue");
        return files;
    }
    const auto& nested = iterator->second;
    return read_zip(std::span(reinterpret_cast<const std::uint8_t*>(nested.data()), nested.size()),
                    select);
}

void save_bytes(const std::filesystem::path& path, std::span<const std::uint8_t> bytes) {
    publishFile(path, {bytes});
}

void check_svg_error(GError* error, std::string_view symbol) {
    const std::unique_ptr<GError, decltype(&g_error_free)> info(error, &g_error_free);
    throw std::runtime_error("Cannot render SVG " + std::string(symbol) + ": " +
                             (info ? info->message : "unknown librsvg error"));
}

struct Raster {
    std::string name;
    int width;
    int height;
    float anchor_x;
    float anchor_y;
    Bytes pixels;
    float advance{};
    int margin{gutter};
    float raster_scale{1};
};

void extend_transparent_colors(Raster& raster) {
    // Keep interpolated sprite edges from picking up black from transparent texels.
    const int row_bytes = raster.width * 4;
    for (int y = 0; y < raster.height; ++y) {
        for (int x = 0; x < raster.width; ++x) {
            auto* pixel = raster.pixels.data() + y * row_bytes + x * 4;
            if (pixel[3] != 0) {
                continue;
            }
            const std::uint8_t* nearest = nullptr;
            int distance = gutter * gutter + 1;
            for (int yy = std::max(0, y - gutter); yy <= std::min(raster.height - 1, y + gutter); ++yy) {
                for (int xx = std::max(0, x - gutter); xx <= std::min(raster.width - 1, x + gutter); ++xx) {
                    const auto* neighbor = raster.pixels.data() + yy * row_bytes + xx * 4;
                    const auto candidate = (yy - y) * (yy - y) + (xx - x) * (xx - x);
                    if (candidate < distance && neighbor[3] != 0) {
                        nearest = neighbor;
                        distance = candidate;
                    }
                }
            }
            if (nearest) {
                std::copy_n(nearest, 3, pixel);
            }
        }
    }
}

Raster rasterize(std::string name, const std::string& document, const std::string& css) {
    GError* error = nullptr;
    Svg svg(rsvg_handle_new_from_data(reinterpret_cast<const guint8*>(document.data()), document.size(),
                                     &error), &g_object_unref);
    if (!svg) {
        check_svg_error(error, name);
    }
    if (!rsvg_handle_set_stylesheet(svg.get(), reinterpret_cast<const guint8*>(css.data()),
                                    css.size(), &error)) {
        check_svg_error(error, name);
    }
    RsvgLength width{};
    RsvgLength height{};
    RsvgRectangle viewbox{};
    gboolean has_viewbox = false;
    rsvg_handle_get_intrinsic_dimensions(svg.get(), nullptr, &width, nullptr, &height,
                                         &has_viewbox, &viewbox);
    if (!has_viewbox || width.unit != RSVG_UNIT_MM || height.unit != RSVG_UNIT_MM ||
        !std::isfinite(viewbox.x) || !std::isfinite(viewbox.y) ||
        !std::isfinite(width.length) || !std::isfinite(height.length) ||
        width.length <= 0.0 || height.length <= 0.0 || width.length > 64.0 || height.length > 64.0 ||
        !(viewbox.width > 0.0) || !(viewbox.height > 0.0)) {
        throw std::runtime_error("Unexpected physical dimensions in S-101 symbol: " + name);
    }
    const double pixel_width = width.length * portrayal_raster_pixels_per_mm;
    const double pixel_height = height.length * portrayal_raster_pixels_per_mm;
    const auto columns = static_cast<int>(std::ceil(pixel_width));
    const auto rows = static_cast<int>(std::ceil(pixel_height));
    Raster raster{std::move(name), columns, rows,
                  static_cast<float>(-viewbox.x * width.length / viewbox.width) * portrayal_pixels_per_mm,
                  static_cast<float>(-viewbox.y * height.length / viewbox.height) * portrayal_pixels_per_mm,
                  Bytes(static_cast<std::size_t>(columns * rows * 4))};
    Surface surface(cairo_image_surface_create(CAIRO_FORMAT_ARGB32, columns, rows), &cairo_surface_destroy);
    Cairo context(cairo_create(surface.get()), &cairo_destroy);
    const RsvgRectangle viewport{0.0, 0.0, pixel_width, pixel_height};
    if (!rsvg_handle_render_document(svg.get(), context.get(), &viewport, &error)) {
        check_svg_error(error, raster.name);
    }
    cairo_surface_flush(surface.get());
    if (cairo_surface_status(surface.get()) != CAIRO_STATUS_SUCCESS ||
        cairo_status(context.get()) != CAIRO_STATUS_SUCCESS) {
        throw std::runtime_error("Cannot allocate SVG raster: " + raster.name);
    }

    const auto* source = cairo_image_surface_get_data(surface.get());
    const auto stride = cairo_image_surface_get_stride(surface.get());
    for (int row = 0; row < rows; ++row) {
        const auto* argb = reinterpret_cast<const std::uint32_t*>(source + row * stride);
        auto* output = raster.pixels.data() + row * columns * 4;
        for (int column = 0; column < columns; ++column) {
            auto value = argb[column];
            const auto alpha = value >> 24U;
            if (alpha == 0) {
                continue;
            }
            const auto straight = [=](std::uint32_t shift) {
                return static_cast<std::uint8_t>((((value >> shift) & 255U) * 255U + alpha / 2U) / alpha);
            };
            output[column * 4 + 0] = straight(16U);
            output[column * 4 + 1] = straight(8U);
            output[column * 4 + 2] = straight(0U);
            output[column * 4 + 3] = static_cast<std::uint8_t>(alpha);
        }
    }
    extend_transparent_colors(raster);
    return raster;
}

std::string stylesheet_name(ChartPalette palette) {
    return std::string("Symbols/") + std::string(palette_name(palette)) + "SvgStyle.css";
}

CatalogueSymbols read_symbols(std::span<const std::uint8_t> archive, ChartPalette palette) {
    const auto stylesheet = stylesheet_name(palette);
    auto entries = read_catalogue(archive, [&](std::string_view name) {
        if (!name.starts_with(catalogue_prefix)) {
            return false;
        }
        name.remove_prefix(catalogue_prefix.size());
        return name == stylesheet ||
               (name.starts_with("Symbols/") && name.ends_with(".svg"));
    });
    const auto css = entries.find(std::string(catalogue_prefix) + stylesheet);
    if (css == entries.end() || entries.size() != official_symbol_count + 1U) {
        throw std::runtime_error("Incomplete IHO S-101 atlas sources");
    }

    CatalogueSymbols symbols;
    symbols.stylesheet = std::move(css->second);
    symbols.svg.reserve(official_symbol_count + supplemental_symbol_count);
    for (auto& [path, source] : entries) {
        if (path.ends_with(".svg")) {
            if (!symbols.svg.emplace(std::filesystem::path(path).stem().string(), std::move(source)).second) {
                throw std::runtime_error("Duplicate symbol name in IHO S-101 atlas sources");
            }
        }
    }
    // The S-52 default for NEWOBJ has no S-101 asset. A cutout keeps the
    // exclamation mark readable over any underlying area in all palettes.
    constexpr auto new_object_shape = R"svg( viewBox="-3 -3 6 6">
        <path class="fCHMGD" fill-rule="evenodd" d="
            M -3,0 A 3,3 0 1 0 3,0 A 3,3 0 1 0 -3,0 Z
            M -.55,-1.9 H .55 L .32,.55 H -.32 Z
            M -.42,1 H .42 V 1.8 H -.42 Z"/>
        </svg>)svg";
    const auto new_object_svg = [&](std::string_view dimensions) {
        return std::string(R"(<svg xmlns="http://www.w3.org/2000/svg" )") +
            std::string(dimensions) + new_object_shape;
    };
    symbols.svg.emplace("NEWOBJ01", new_object_svg(R"(width="6mm" height="6mm")"));
    symbols.svg.emplace("NEWOBJ01L", new_object_svg(R"(width="1.6mm" height="1.6mm")"));
    // A small solid summit triangle, centered at the measured location.
    symbols.svg.emplace("OSMPEAK", R"svg(<svg xmlns="http://www.w3.org/2000/svg"
        width="2.4mm" height="2.1mm" viewBox="-8 -7 16 14">
        <path class="fCHBLK" d="M0,-6.5 L7.5,6.5 H-7.5 Z"/></svg>)svg");
    // The mouth of a cave, so it does not read as a village or another place.
    symbols.svg.emplace("OSMCAVE", R"svg(<svg xmlns="http://www.w3.org/2000/svg"
        width="2.8mm" height="2.4mm" viewBox="-8.5 -7.5 17 14.6">
        <path class="fCHBLK" d="M-8,6.5 V.5 A8,7.5 0 0 1 8,.5 V6.5 H4 V1.5 A4,4 0 0 0 -4,1.5 V6.5 Z"/></svg>)svg");
    // The Inland ECDIS 2.4 overview marks identify the sign's function.
    // The chart record retains the specific notice and its orientation.
    constexpr std::string_view notice_frame =
        R"svg(<svg xmlns="http://www.w3.org/2000/svg" width="3.5mm" height="3.5mm" viewBox="-7.5 -7.5 15 15">
        <rect x="-6.5" y="-6.5" width="13" height="13" class="fCHBLK"/>)svg";
    const auto notice = [&](std::string_view name, std::string_view board, std::string_view sign = {}) {
        symbols.svg.emplace(name, std::string(notice_frame) + std::string(board) + std::string(sign) + "</svg>");
    };
    constexpr std::string_view red_board =
        R"svg(<rect x="-5.5" y="-5.5" width="11" height="11" class="fCHRED"/>)svg";
    notice("NOTMRK01", red_board, R"svg(<path class="fCHWHT" d="M-3.5,2.5 2.5,-3.5 H3.5 V-2.5 L-2.5,3.5 H-3.5Z"/>)svg");
    notice("NOTMRK02", red_board, R"svg(<rect x="-3.5" y="-3.5" width="7" height="7" class="fCHWHT"/>)svg");
    notice("NOTMRK03", R"svg(<rect x="-5.5" y="-5.5" width="11" height="11" class="fRESBL"/>)svg");
    for (const auto& symbol : communitySymbols) symbols.svg.emplace(symbol.name, communitySvg(symbol));
    return symbols;
}

PortrayalAtlas pack_atlas(std::span<const std::uint8_t> archive, ChartPalette palette,
                         const PaletteColors& colors) {
    const auto symbols = read_symbols(archive, palette);
    std::vector<Raster> rasters;
    rasters.reserve(atlas_entry_count);
    // Packing depends on the sorted dimensions. Keep the transparent
    // bitmaps compressed while finding the layout, then unpack one at a time.
    const auto stage = [&](Raster raster) {
        raster.pixels = zstdCompressCompact(raster.pixels, 1);
        rasters.push_back(std::move(raster));
    };
    for (const auto& [name, source] : symbols.svg) {
        stage(rasterize(name, source, symbols.stylesheet));
    }
    constexpr float screen_size = portrayal_pixels_per_mm / portrayal_raster_pixels_per_mm;
    for (auto& glyph : make_chart1_glyphs(portrayal_raster_pixels_per_mm,
                                         colors.color("CHBLK"), colors.color("CHMGD"))) {
        const float glyph_size = screen_size / glyph.raster_scale;
        Raster raster{chart1_glyph_name(glyph.code, glyph.magenta), glyph.width, glyph.height,
                      glyph.baseline_x * glyph_size, glyph.baseline_y * glyph_size,
                      std::move(glyph.rgba), glyph.advance * glyph_size, 0, glyph.raster_scale};
        extend_transparent_colors(raster);
        stage(std::move(raster));
    }
    if (rasters.size() != atlas_entry_count) {
        throw std::runtime_error("Incomplete Chart 1 label glyph set");
    }
    std::ranges::sort(rasters, [](const Raster& a, const Raster& b) {
        const int ah = a.height + 2 * a.margin, bh = b.height + 2 * b.margin;
        if (ah != bh) {
            return ah > bh;
        }
        return a.name < b.name;
    });

    struct Position { int x; int y; };
    std::vector<Position> locations;
    // Glyph bitmaps already include two transparent pixels on each
    // edge. Keep the extra gutter for SVGs and reuse free shelf ends.
    struct Shelf { int y, height, used; };
    std::vector<Shelf> shelves;
    int atlas_height = 0;
    for (const auto& raster : rasters) {
        const auto width = raster.width + 2 * raster.margin;
        const auto height = raster.height + 2 * raster.margin;
        if (width > atlas_width) throw std::runtime_error("Symbol exceeds GPU atlas width");
        auto row = std::ranges::find_if(shelves, [&](const Shelf& shelf) {
            return height <= shelf.height && shelf.used + width <= atlas_width;
        });
        if (row == shelves.end()) {
            shelves.push_back({atlas_height, height, 0});
            row = shelves.end() - 1;
            atlas_height += height;
        }
        locations.push_back({row->used + raster.margin, row->y + raster.margin});
        row->used += width;
    }
    if (atlas_height > atlas_height_limit) {
        throw std::runtime_error("IHO S-101 symbols exceed the GPU atlas dimensions");
    }

    PortrayalAtlas atlas;
    atlas.palette = palette;
    atlas.image.width = atlas_width;
    atlas.image.height = static_cast<std::uint32_t>(atlas_height);
    atlas.image.rgba.resize(static_cast<std::size_t>(atlas_width * atlas_height * 4));
    const auto uv_x = [](int px) { return static_cast<float>(px) / atlas_width; };
    const auto uv_y = [=](int px) { return static_cast<float>(px) / static_cast<float>(atlas_height); };
    for (std::size_t index = 0; index < rasters.size(); ++index) {
        const auto& raster = rasters[index];
        const auto location = locations[index];
        const auto pixels = zstdDecompress(raster.pixels, std::size_t(raster.width) * raster.height * 4);
        for (int row = 0; row < raster.height; ++row) {
            const auto* begin = pixels.data() + row * raster.width * 4;
            auto* destination = atlas.image.rgba.data() +
                                ((location.y + row) * atlas_width + location.x) * 4;
            std::copy_n(begin, raster.width * 4, destination);
        }
        atlas.symbols.emplace(raster.name,
            AtlasSymbol{static_cast<float>(raster.width) * screen_size / raster.raster_scale,
                        static_cast<float>(raster.height) * screen_size / raster.raster_scale,
                        raster.anchor_x, raster.anchor_y,
                        uv_x(location.x), uv_y(location.y),
                        uv_x(location.x + raster.width), uv_y(location.y + raster.height),
                        raster.advance});
    }
    return atlas;
}

void append_u32(Bytes& output, std::uint32_t value) {
    for (unsigned shift = 0; shift < 32; shift += 8) {
        output.push_back(static_cast<std::uint8_t>(value >> shift));
    }
}

std::string layout_digest(std::span<const std::uint8_t> records) {
    Bytes layout(portrayal_cache_version.begin(), portrayal_cache_version.end());
    layout.insert(layout.end(), records.begin(), records.end());
    return hex_digest(sha256(layout));
}

void save_atlas(const std::filesystem::path& path, PortrayalAtlas& atlas) {
    Bytes output(portrayal_cache_version.begin(), portrayal_cache_version.end());
    output.reserve(atlas.image.rgba.size() / 8U + atlas_entry_count * 48U);
    append_u32(output, static_cast<std::uint32_t>(atlas.palette));
    const auto records = output.size();
    append_u32(output, atlas.image.width);
    append_u32(output, atlas.image.height);
    append_u32(output, static_cast<std::uint32_t>(atlas.symbols.size()));
    std::vector<std::string> names;
    names.reserve(atlas.symbols.size());
    for (const auto& [name, symbol] : atlas.symbols) {
        names.push_back(name);
    }
    std::ranges::sort(names);
    for (const auto& name : names) {
        const auto& symbol = atlas.symbols.at(name);
        append_u32(output, static_cast<std::uint32_t>(name.size()));
        output.insert(output.end(), name.begin(), name.end());
        for (auto value : {symbol.width, symbol.height, symbol.anchor_x, symbol.anchor_y,
                           symbol.u0, symbol.v0, symbol.u1, symbol.v1, symbol.advance}) {
            append_u32(output, std::bit_cast<std::uint32_t>(value));
        }
    }
    atlas.layout_digest = layout_digest(std::span(output).subspan(records));
    const auto pixels = zstdCompressCompact(atlas.image.rgba);
    append_u32(output, static_cast<std::uint32_t>(pixels.size()));
    output.insert(output.end(), pixels.begin(), pixels.end());
    const auto digest = sha256(output);
    output.insert(output.end(), digest.begin(), digest.end());
    save_bytes(path, output);
    atlas.digest = hex_digest(digest);
}

std::span<const std::uint8_t> consume(std::span<const std::uint8_t>& input, std::size_t count) {
    if (input.size() < count) {
        throw std::runtime_error("Truncated IHO S-101 atlas cache");
    }
    const auto value = input.first(count);
    input = input.subspan(count);
    return value;
}

std::uint32_t read_u32(std::span<const std::uint8_t>& input) {
    const auto bytes = consume(input, 4);
    std::uint32_t result = 0;
    for (unsigned index = 0; index < bytes.size(); ++index) {
        result |= std::uint32_t(bytes[index]) << (index * 8U);
    }
    return result;
}

float read_float(std::span<const std::uint8_t>& input) {
    const auto value = std::bit_cast<float>(read_u32(input));
    if (!std::isfinite(value)) {
        throw std::runtime_error("Invalid IHO S-101 atlas coordinate");
    }
    return value;
}

// Recompute a large derived file's SHA-256 only when the file has changed
// since it was last verified. The sidecar records the file's identity.
struct FileIdentity {
    std::uint64_t device{};
    std::uint64_t inode{};
    std::uint64_t size{};
    std::int64_t modified_ns{};

    bool operator==(const FileIdentity&) const = default;
};

std::optional<FileIdentity> identity(const std::filesystem::path& path) {
    chart::platform::FileInfo status {};
    if (chart::platform::stat(path, &status) != 0) {
        return std::nullopt;
    }
    return FileIdentity{static_cast<std::uint64_t>(status.st_dev), static_cast<std::uint64_t>(status.st_ino),
                        static_cast<std::uint64_t>(status.st_size),
                        static_cast<std::int64_t>(status.st_mtim.tv_sec) * 1'000'000'000LL + status.st_mtim.tv_nsec};
}

std::filesystem::path verified_sidecar(const std::filesystem::path& path) {
    return path.string() + ".verified";
}

std::optional<std::string> verified_digest(const std::filesystem::path& path) {
    const auto current = identity(path);
    std::ifstream file(verified_sidecar(path));
    FileIdentity recorded;
    std::string digest;
    if (!current || !(file >> recorded.device >> recorded.inode >> recorded.size >> recorded.modified_ns >> digest) ||
        recorded != *current || digest.size() != sha256_bytes * 2U) {
        return std::nullopt;
    }
    return digest;
}

void record_verified(const std::filesystem::path& path, std::string_view digest) {
    const auto current = identity(path);
    if (!current) {
        return;
    }
    const auto text = std::to_string(current->device) + ' ' + std::to_string(current->inode) + ' ' +
        std::to_string(current->size) + ' ' + std::to_string(current->modified_ns) + ' ' + std::string(digest) + '\n';
    try {
        save_bytes(verified_sidecar(path), std::span(reinterpret_cast<const std::uint8_t*>(text.data()), text.size()));
    } catch (const std::exception&) {
        // The sidecar only saves time on the next run.
    }
}

PortrayalAtlas read_atlas(const std::filesystem::path& path, ChartPalette palette) {
    // The sidecar check runs before the read, so a file replaced in between
    // fails the recorded identity on the next run instead of passing now.
    const auto known_digest = verified_digest(path);
    const auto bytes = read_bytes(path, pixel_limit + pixel_limit / 64U + atlas_entry_count * 64U);
    if (bytes.size() < sha256_bytes) {
        throw std::runtime_error("Truncated IHO S-101 atlas cache");
    }
    std::span input(bytes.data(), bytes.size() - sha256_bytes);
    const auto stored = std::span(bytes).last(sha256_bytes);
    std::string digest;
    if (known_digest && hex_digest(stored) == *known_digest) {
        digest = *known_digest;
    } else {
        const auto computed = sha256(input);
        if (!std::ranges::equal(computed, stored)) {
            throw std::runtime_error("IHO S-101 atlas cache checksum mismatch");
        }
        digest = hex_digest(computed);
        record_verified(path, digest);
    }
    if (!std::ranges::equal(consume(input, portrayal_cache_version.size()), portrayal_cache_version) ||
        read_u32(input) != static_cast<std::uint32_t>(palette)) {
        throw std::runtime_error("IHO S-101 atlas cache checksum or version mismatch");
    }

    PortrayalAtlas atlas;
    atlas.palette = palette;
    const auto* records = input.data();
    atlas.image.width = read_u32(input);
    atlas.image.height = read_u32(input);
    const auto count = read_u32(input);
    if (atlas.image.width != atlas_width || atlas.image.height == 0 ||
        atlas.image.height > atlas_height_limit || count != atlas_entry_count) {
        throw std::runtime_error("Invalid IHO S-101 atlas dimensions");
    }
    for (std::size_t i = 0; i < count; ++i) {
        const auto name = consume(input, read_u32(input));
        const AtlasSymbol symbol{read_float(input), read_float(input), read_float(input),
                                 read_float(input), read_float(input), read_float(input),
                                 read_float(input), read_float(input), read_float(input)};
        const auto inserted = atlas.symbols.emplace(std::string(name.begin(), name.end()), symbol);
        if (name.empty() || name.size() > 32 || !inserted.second || symbol.width <= 0 ||
            symbol.height <= 0 || symbol.advance < 0 || symbol.u0 < 0 || symbol.v0 < 0 || symbol.u1 > 1 ||
            symbol.v1 > 1 || symbol.u0 >= symbol.u1 || symbol.v0 >= symbol.v1) {
            throw std::runtime_error("Invalid IHO S-101 atlas record");
        }
    }
    atlas.layout_digest = layout_digest(std::span(records, input.data()));
    const auto pixels = consume(input, read_u32(input));
    if (!input.empty()) {
        throw std::runtime_error("Invalid IHO S-101 atlas pixel data");
    }
    atlas.image.rgba = zstdDecompress(pixels, std::size_t{atlas.image.width} * atlas.image.height * 4U);
    atlas.digest = std::move(digest);
    atlas.cache_hit = true;
    return atlas;
}

std::string stylesheet_file(ChartPalette palette) {
    return std::string(catalogue_prefix) + stylesheet_name(palette);
}

bool rule_name(std::string_view name) {
    if (!name.starts_with(catalogue_prefix)) {
        return false;
    }
    name.remove_prefix(catalogue_prefix.size());
    return name.starts_with("Rules/") && name.ends_with(".lua");
}

bool pattern_name(std::string_view name) {
    if (!name.starts_with(catalogue_prefix) || !name.ends_with(".xml")) {
        return false;
    }
    name.remove_prefix(catalogue_prefix.size());
    return name.starts_with("LineStyles/") || name.starts_with("AreaFills/");
}

void check_patterns(const Entries& entries) {
    // The pinned 2.1.0 catalogue contains 65 line styles and 25 area fills.
    if (entries.size() != 90) {
        throw std::runtime_error("IHO catalogue lacks the complete Chart 1 line and fill definitions");
    }
}

Entries rules_by_module(const Entries& entries) {
    Entries rules;
    for (const auto& [name, contents] : entries) {
        rules.emplace(std::filesystem::path(name).stem().string(), contents);
    }
    return rules;
}

// Extract everything portrayal reads from the verified ZIP, in one pass over each archive.
std::shared_ptr<PreparedCatalogue> prepare_from_archive(std::span<const std::uint8_t> archive) {
    std::array<std::string, all_palettes.size()> stylesheets;
    std::ranges::transform(all_palettes, stylesheets.begin(), stylesheet_file);
    auto entries = read_catalogue(archive, [&](std::string_view name) {
        return rule_name(name) || pattern_name(name) || std::ranges::find(stylesheets, name) != stylesheets.end();
    });
    auto prepared = std::make_shared<PreparedCatalogue>();
    Entries rules;
    for (auto& [name, contents] : entries) {
        if (rule_name(name)) {
            rules.emplace(name, std::move(contents));
        } else if (pattern_name(name)) {
            prepared->patterns.emplace(name, std::move(contents));
        }
    }
    for (std::size_t index = 0; index < all_palettes.size(); ++index) {
        const auto stylesheet = entries.find(stylesheets[index]);
        if (stylesheet == entries.end()) {
            throw std::runtime_error("Incomplete IHO S-101 color table sources");
        }
        prepared->stylesheets.emplace(palette_name(all_palettes[index]), std::move(stylesheet->second));
    }
    check_patterns(prepared->patterns);
    prepared->rules = rules_by_module(rules);
    if (prepared->rules.empty()) {
        throw std::runtime_error("IHO catalogue lacks its portrayal rules");
    }
    prepared->bytecode = compile_catalogue_rules(prepared->rules);
    return prepared;
}

// One prepared catalogue per ZIP path, shared by every thread of the process.
std::mutex registry_mutex;
std::map<std::filesystem::path, std::shared_ptr<const PreparedCatalogue>>& registry() {
    static std::map<std::filesystem::path, std::shared_ptr<const PreparedCatalogue>> entries;
    return entries;
}

void register_prepared(const std::filesystem::path& catalogue, std::shared_ptr<const PreparedCatalogue> prepared) {
    const std::scoped_lock lock(registry_mutex);
    registry()[catalogue] = std::move(prepared);
}

std::shared_ptr<const PreparedCatalogue> registered(const std::filesystem::path& catalogue) {
    const std::scoped_lock lock(registry_mutex);
    const auto found = registry().find(catalogue);
    return found == registry().end() ? nullptr : found->second;
}

void append_text(Bytes& output, std::string_view text) {
    append_u32(output, static_cast<std::uint32_t>(text.size()));
    output.insert(output.end(), text.begin(), text.end());
}

std::string read_text(std::span<const std::uint8_t>& input) {
    const auto size = read_u32(input);
    const auto bytes = consume(input, size);
    return {bytes.begin(), bytes.end()};
}

void append_entries(Bytes& output, const Entries& entries) {
    std::vector<const Entries::value_type*> sorted;
    sorted.reserve(entries.size());
    for (const auto& entry : entries) {
        sorted.push_back(&entry);
    }
    std::ranges::sort(sorted, {}, [](const auto* entry) { return entry->first; });
    append_u32(output, static_cast<std::uint32_t>(sorted.size()));
    for (const auto* entry : sorted) {
        append_text(output, entry->first);
        append_text(output, entry->second);
    }
}

Entries read_entries(std::span<const std::uint8_t>& input) {
    Entries entries;
    const auto count = read_u32(input);
    for (std::uint32_t index = 0; index < count; ++index) {
        auto name = read_text(input);
        auto contents = read_text(input);
        if (!entries.emplace(std::move(name), std::move(contents)).second) {
            throw std::runtime_error("Duplicate entry in the prepared IHO catalogue");
        }
    }
    return entries;
}

// The prepared catalogue is checked with SHA-256 because it carries Lua
// bytecode, which Lua loads without verifying it.
void save_prepared(const std::filesystem::path& path, const PreparedCatalogue& prepared) {
    Bytes output(prepared_version.begin(), prepared_version.end());
    append_text(output, portrayal_catalogue_sha256);
    append_text(output, catalogue_bytecode_tag());
    append_entries(output, prepared.rules);
    append_entries(output, prepared.bytecode);
    append_entries(output, prepared.patterns);
    append_entries(output, prepared.stylesheets);
    const auto digest = sha256(output);
    output.insert(output.end(), digest.begin(), digest.end());
    save_bytes(path, output);
}

std::shared_ptr<PreparedCatalogue> read_prepared(const std::filesystem::path& path, bool& stale_bytecode) {
    const auto bytes = read_bytes(path, prepared_limit);
    if (bytes.size() < sha256_bytes) {
        throw std::runtime_error("Truncated prepared IHO catalogue");
    }
    std::span input(bytes.data(), bytes.size() - sha256_bytes);
    if (!std::ranges::equal(sha256(input), std::span(bytes).last(sha256_bytes)) ||
        !std::ranges::equal(consume(input, prepared_version.size()), prepared_version) ||
        read_text(input) != portrayal_catalogue_sha256) {
        throw std::runtime_error("Prepared IHO catalogue checksum or version mismatch");
    }
    const auto lua_release = read_text(input);
    auto prepared = std::make_shared<PreparedCatalogue>();
    prepared->rules = read_entries(input);
    prepared->bytecode = read_entries(input);
    prepared->patterns = read_entries(input);
    prepared->stylesheets = read_entries(input);
    if (!input.empty() || prepared->rules.empty()) {
        throw std::runtime_error("Invalid prepared IHO catalogue");
    }
    check_patterns(prepared->patterns);
    for (const auto palette : all_palettes) {
        if (!prepared->stylesheets.contains(std::string(palette_name(palette)))) {
            throw std::runtime_error("Prepared IHO catalogue lacks a color table");
        }
    }
    // Bytecode is specific to the Lua library that made it. Recompile from the
    // stored sources when this program runs with a different one.
    stale_bytecode = lua_release != catalogue_bytecode_tag() || prepared->bytecode.size() != prepared->rules.size() ||
        !catalogue_bytecode_current(*prepared);
    if (stale_bytecode) {
        prepared->bytecode = compile_catalogue_rules(prepared->rules);
    }
    return prepared;
}

} // namespace

void download_official_portrayal_bundle(const std::filesystem::path& destination, std::stop_token stop) {
    try {
        downloadPortrayalBundle(portrayal_catalogue_url, destination, stop);
        (void)verified_archive(destination);
        return;
    } catch (const std::runtime_error& failure) {
        if (stop.stop_requested()) throw;
        std::clog << failure.what() << '\n' << "Trying the pinned official IHO S-101 release source\n";
    }
    const auto url = "https://codeload.github.com/iho-ohi/S-101_Portrayal-Catalogue/zip/" + std::string(source_commit);
    downloadPortrayalBundle(url, destination, stop);
    (void)verified_archive(destination);
}

PortrayalAtlas load_portrayal_atlas(const std::filesystem::path& cache_directory,
                                    const std::filesystem::path& local_catalogue, bool offline,
                                    ChartPalette palette) {
    std::filesystem::create_directories(cache_directory);
    const auto source_path = local_catalogue.empty() ? cache_directory / bundle_name : local_catalogue;
    // Open, download and verify the ZIP only if a derived cache is missing.
    Bytes archive;
    const auto source = [&]() -> std::span<const std::uint8_t> {
        if (!archive.empty()) {
            return archive;
        }
        if (!local_catalogue.empty()) {
            archive = verified_archive(local_catalogue);
            return archive;
        }
        if (std::filesystem::exists(source_path)) {
            try {
                archive = verified_archive(source_path);
            } catch (const std::runtime_error&) {
                if (offline) {
                    throw;
                }
            }
        }
        if (archive.empty()) {
            if (offline) {
                throw std::runtime_error("IHO S-101 catalogue is absent from the offline cache: " +
                                         source_path.string());
            }
            StagedFile download(source_path);
            download_official_portrayal_bundle(download.path());
            archive = verified_archive(download.path());
            download.publish();
        }
        return archive;
    };

    auto prepared = registered(source_path);
    if (!prepared) {
        const auto prepared_path = cache_directory / (std::string(prepared_version) + ".bundle");
        std::shared_ptr<PreparedCatalogue> loaded;
        bool rewrite = true;
        if (std::filesystem::exists(prepared_path)) {
            try {
                loaded = read_prepared(prepared_path, rewrite);
            } catch (const std::runtime_error&) {
                // A partial or stale derived cache can be regenerated from the verified source.
            }
        }
        if (!loaded) {
            loaded = prepare_from_archive(source());
        }
        if (rewrite) {
            save_prepared(prepared_path, *loaded);
        }
        prepared = std::move(loaded);
        register_prepared(source_path, prepared);
    }

    const auto stylesheet = [&](ChartPalette selected) -> const std::string& {
        return prepared->stylesheets.at(std::string(palette_name(selected)));
    };
    PaletteColors colors(stylesheet(ChartPalette::day), stylesheet(palette));
    const auto cache_path = cache_directory / (std::string(portrayal_cache_version) + "-" +
                                               std::string(palette_name(palette)) + ".atlas");
    if (std::filesystem::exists(cache_path)) {
        try {
            auto atlas = read_atlas(cache_path, palette);
            atlas.catalogue = source_path;
            atlas.prepared = prepared;
            atlas.colors = std::move(colors);
            return atlas;
        } catch (const std::runtime_error&) {
            // A partial or stale derived cache can be regenerated from the verified source.
        }
    }
    auto atlas = pack_atlas(source(), palette, colors);
    atlas.catalogue = source_path;
    atlas.prepared = prepared;
    atlas.colors = std::move(colors);
    save_atlas(cache_path, atlas);
    record_verified(cache_path, atlas.digest);
    return atlas;
}

bool current_portrayal_cache_file(std::string_view name) {
    return name == bundle_name || name.starts_with(portrayal_cache_version) || name.starts_with(prepared_version);
}

int prepare_portrayal_catalogue(const std::filesystem::path& cache_directory,
                                const std::filesystem::path& local_catalogue, bool offline, std::stop_token stop) {
    int built = 0;
    for (const auto palette : all_palettes) {
        if (stop.stop_requested()) break;
        built += !load_portrayal_atlas(cache_directory, local_catalogue, offline, palette).cache_hit;
    }
    return built;
}

std::shared_ptr<const PreparedCatalogue> prepared_catalogue(const std::filesystem::path& catalogue) {
    if (auto prepared = registered(catalogue)) {
        return prepared;
    }
    std::shared_ptr<const PreparedCatalogue> prepared = prepare_from_archive(verified_archive(catalogue));
    const std::scoped_lock lock(registry_mutex);
    // Another thread may have prepared the same ZIP meanwhile: keep the first.
    return registry().emplace(catalogue, std::move(prepared)).first->second;
}

CatalogueSymbols load_catalogue_symbols(const std::filesystem::path& path, ChartPalette palette) {
    return read_symbols(verified_archive(path), palette);
}

} // namespace chart
