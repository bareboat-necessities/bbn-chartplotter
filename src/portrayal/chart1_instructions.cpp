/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "portrayal/chart1_instructions.hpp"

#include <cairo.h>
#ifdef _WIN32
#include "platform/files.hpp"
#include "cache/cache_file.hpp"
#include <cairo-ft.h>
#endif
#include <fribidi.h>
#include <glib.h>

#include <algorithm>
#include <charconv>
#include <cmath>
#include <memory>
#include <optional>
#include <stdexcept>
#include <utility>

namespace chart {
namespace {

std::string_view trim(std::string_view value) {
    constexpr std::string_view whitespace = " \t\r\n";
    const auto first = value.find_first_not_of(whitespace);
    if (first == std::string_view::npos) {
        return {};
    }
    return value.substr(first, value.find_last_not_of(whitespace) - first + 1);
}

std::vector<std::string_view> split_unquoted(std::string_view value, char separator) {
    std::vector<std::string_view> parts;
    bool quoted = false;
    std::size_t start = 0;
    for (std::size_t i = 0; i < value.size(); ++i) {
        if (value[i] == '\'') {
            quoted = !quoted;
        } else if (value[i] == separator && !quoted) {
            parts.push_back(trim(value.substr(start, i - start)));
            start = i + 1;
        }
    }
    if (!quoted) {
        parts.push_back(trim(value.substr(start)));
    }
    return parts;
}

template <class Number>
std::optional<Number> number(std::string_view field) {
    if (field.empty()) {
        return std::nullopt;
    }
    Number value{};
    const auto* end = field.data() + field.size();
    const auto result = std::from_chars(field.data(), end, value);
    if (result.ec == std::errc{} && result.ptr == end && std::isfinite(value)) {
        return value;
    }
    return std::nullopt;
}

std::optional<std::string> text_literal(std::string_view field) {
    if (field.size() < 2 || field.front() != '\'' || field.back() != '\'') {
        return std::nullopt;
    }
    field.remove_prefix(1);
    field.remove_suffix(1);
    if (!g_utf8_validate(field.data(), static_cast<gssize>(field.size()), nullptr)) {
        return std::nullopt;
    }
    std::string text;
    text.reserve(field.size());
    for (std::size_t i = 0; i < field.size(); ++i) {
        const auto code = static_cast<unsigned char>(field[i]);
        if (code < 32 || code == 127) {
            return std::nullopt;
        }
        if (code == '\'') {
            ++i;
            if (i == field.size() || field[i] != '\'') {
                return std::nullopt;
            }
        }
        text.push_back(static_cast<char>(code));
    }
    return text;
}

std::optional<Chart1PointInstruction> parse_symbol(const std::vector<std::string_view>& fields) {
    // The fields after the rotation offset one of several marks at a position.
    if (fields.empty() || (fields.size() > 2 && fields.size() != 4) || fields[0].empty()) {
        return std::nullopt;
    }
    if (!std::ranges::all_of(fields[0], [](char code) {
            return (code >= 'A' && code <= 'Z') || (code >= '0' && code <= '9') || code == '_';
        })) {
        return std::nullopt;
    }
    Chart1PointInstruction result;
    result.symbol = fields[0];
    if (fields.size() >= 2) {
        const auto angle = number<float>(fields[1]);
        if (!angle || *angle < 0 || *angle > 360) {
            return std::nullopt;
        }
        result.rotation_degrees = *angle;
    }
    if (fields.size() == 4) {
        const auto x = number<float>(fields[2]), y = number<float>(fields[3]);
        if (!x || !y || !std::isfinite(*x) || !std::isfinite(*y)) return std::nullopt;
        result.offset_x_mm = *x;
        result.offset_y_mm = *y;
    }
    return result;
}

std::optional<Chart1PointInstruction> parse_text(const std::vector<std::string_view>& fields, bool s52_text) {
    // A tenth field, the rotation, comes only from text that an S-101 producer placed.
    if (fields.size() < 9 || fields.size() > 10 || (fields[7] != "CHBLK" && fields[7] != "CHMGD")) {
        return std::nullopt;
    }
    auto label = text_literal(fields[0]);
    const auto horizontal = number<unsigned>(fields[1]);
    const auto vertical = number<unsigned>(fields[2]);
    const auto font = text_literal(fields[4]);
    if (!label || label->empty() || !horizontal || *horizontal < 1 || *horizontal > 3 ||
        !vertical || *vertical < 1 || *vertical > 3 || !font || font->size() != 5) {
        return std::nullopt;
    }
    const auto pica = number<unsigned>(std::string_view(*font).substr(3));
    const auto offset_x = number<float>(fields[5]);
    const auto offset_y = number<float>(fields[6]);
    const auto rotation = fields.size() == 10 ? number<float>(fields[9]) : std::optional(0.0F);
    if (!pica || *pica == 0 || !offset_x || !offset_y || !rotation) {
        return std::nullopt;
    }

    Chart1PointInstruction result;
    result.text = std::move(*label);
    result.horizontal_justification = *horizontal;
    result.vertical_justification = *vertical;
    result.text_body_mm = static_cast<float>(*pica) * 0.351F;
    result.offset_x_mm = *offset_x * result.text_body_mm;
    // S-52 YOFFS is downwards. The renderer's portrayal offsets are upwards.
    result.offset_y_mm = (s52_text ? -*offset_y : *offset_y) * result.text_body_mm;
    result.rotation_degrees = *rotation;
    result.magenta = fields[7] == "CHMGD";
    result.s52_text = s52_text;
    if (!std::isfinite(result.offset_x_mm) || !std::isfinite(result.offset_y_mm)) {
        return std::nullopt;
    }
    return result;
}

using Surface = std::unique_ptr<cairo_surface_t, decltype(&cairo_surface_destroy)>;
using Context = std::unique_ptr<cairo_t, decltype(&cairo_destroy)>;
using FontOptions = std::unique_ptr<cairo_font_options_t, decltype(&cairo_font_options_destroy)>;

void check_cairo(cairo_status_t status) {
    if (status != CAIRO_STATUS_SUCCESS) {
        throw std::runtime_error(std::string("Rasterizing Chart 1 text: ") + cairo_status_to_string(status));
    }
}

void selectJapaneseFont(cairo_t* context) {
#ifdef _WIN32
    // The portable ZIP must work without installed East Asian language packs.
    // Cairo can cache a scaled font beyond the life of the drawing context.
    // Keep its FreeType face and underlying bytes attached until the last use.
    const auto path = platform::executablePath().parent_path().parent_path() /
                      "share/fonts/NotoSansCJKjp-Regular.otf";
    if (std::filesystem::is_regular_file(path)) {
        struct Font {
            std::vector<std::uint8_t> bytes;
            FT_Library library{};
            FT_Face face{};
            ~Font() {
                if (face) FT_Done_Face(face);
                if (library) FT_Done_FreeType(library);
            }
        };
        auto font = std::make_unique<Font>();
        font->bytes = readWholeFile(path, 32U << 20);
        if (FT_Init_FreeType(&font->library) ||
            FT_New_Memory_Face(font->library, font->bytes.data(), static_cast<FT_Long>(font->bytes.size()),
                               0, &font->face)) {
            throw std::runtime_error("Cannot load bundled Japanese chart font");
        }
        const std::unique_ptr<cairo_font_face_t, decltype(&cairo_font_face_destroy)> face(
            cairo_ft_font_face_create_for_ft_face(font->face, 0), cairo_font_face_destroy);
        check_cairo(cairo_font_face_status(face.get()));
        static cairo_user_data_key_t key{};
        check_cairo(cairo_font_face_set_user_data(face.get(), &key, font.get(),
                    [](void* data) { delete static_cast<Font*>(data); }));
        font.release();
        cairo_set_font_face(context, face.get());
        return;
    }
#endif
    cairo_select_font_face(context, "Noto Sans CJK JP", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_NORMAL);
}

} // namespace

std::vector<Chart1PointInstruction> parse_chart1_point_instructions(std::string_view instructions,
                                                                    bool s52_text) {
    std::vector<Chart1PointInstruction> result;
    for (const auto command : split_unquoted(instructions, ';')) {
        if (command.size() < 4 || command[2] != '(' || command.back() != ')') {
            continue;
        }
        const auto kind = command.substr(0, 2);
        if (kind != "SY" && kind != "TX") {
            continue;
        }
        const auto fields = split_unquoted(command.substr(3, command.size() - 4), ',');
        auto instruction = kind == "SY" ? parse_symbol(fields) : parse_text(fields, s52_text);
        if (instruction) {
            result.push_back(std::move(*instruction));
        }
    }
    return result;
}

std::u32string chart1_label_codes(std::string_view text) {
    if (text.empty()) return {};
    // Normalize for portrayal only. Keep original spellings for inspection.
    std::unique_ptr<char, decltype(&g_free)> composed(nullptr, g_free);
    if (std::ranges::any_of(text, [](unsigned char c) { return c >= 0x80; }) &&
        text.find('\0') == text.npos) {
        composed.reset(g_utf8_normalize(text.data(), text.size(), G_NORMALIZE_NFC));
        if (composed) text = composed.get();
    }
    std::u32string result;
    result.reserve(text.size());
    bool bidi = false;
    const char* const end = text.data() + text.size();
    for (auto cursor = text.data(); cursor < end;) {
        const auto code = g_utf8_get_char_validated(cursor, end - cursor);
        if (code == static_cast<gunichar>(-1) || code == static_cast<gunichar>(-2)) {
            result.push_back(U'?');
            ++cursor;
            continue;
        }
        cursor = g_utf8_next_char(cursor);
        if (code == 0x200b) continue; // zero-width break in OSM place names
        if (!bidi && code >= 0x0590) {
            const auto type = fribidi_get_bidi_type(code);
            bidi = FRIBIDI_IS_RTL(type) || FRIBIDI_IS_EXPLICIT_OR_BN(type) ||
                   FRIBIDI_IS_ISOLATE(type) || code == 0x200e;
        }
        result.push_back(g_unichar_isspace(code) ? U' ' : code);
    }
    if (bidi) {
        // A chart label is one line. Resolve the entire mixed-language
        // line before atlas lookup so joining forms, digits and separators
        // follow their surrounding text. Inspection retains logical UTF-8.
        if (!std::in_range<FriBidiStrIndex>(result.size())) throw std::length_error("Chart label too long");
        const auto length = static_cast<FriBidiStrIndex>(result.size());
        const std::vector<FriBidiChar> logical(result.begin(), result.end());
        std::vector<FriBidiChar> visual(logical.size());
        FriBidiParType direction = FRIBIDI_PAR_ON;
        if (!fribidi_log2vis(logical.data(), length, &direction, visual.data(), nullptr, nullptr, nullptr))
            throw std::runtime_error("Cannot shape chart label");
        const auto count = fribidi_remove_bidi_marks(visual.data(), length, nullptr, nullptr, nullptr);
        if (count < 0) throw std::runtime_error("Cannot resolve chart label direction");
        result.assign(visual.begin(), visual.begin() + count);
        std::erase_if(result, [](char32_t code) {
            return code == 0x061c || FRIBIDI_IS_ISOLATE(fribidi_get_bidi_type(code));
        });
    }
    for (auto& code : result)
        if (!chart1_glyph_supported(code)) code = U'?';
    return result;
}

void set_chart1_font(cairo_t* context, double pixels_per_mm) {
    cairo_select_font_face(context, "DejaVu Sans", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_NORMAL);
    const FontOptions options(cairo_font_options_create(), cairo_font_options_destroy);
    check_cairo(cairo_font_options_status(options.get()));
    cairo_font_options_set_hint_style(options.get(), CAIRO_HINT_STYLE_NONE);
    cairo_font_options_set_hint_metrics(options.get(), CAIRO_HINT_METRICS_OFF);
    cairo_set_font_options(context, options.get());
    cairo_set_font_size(context, chart1_reference_text_mm * pixels_per_mm);
    check_cairo(cairo_status(context));
}

const Chart1FontMetrics& chart1_font_metrics() {
    static const auto metrics = [] {
        const Surface surface(cairo_image_surface_create(CAIRO_FORMAT_A8, 1, 1), cairo_surface_destroy);
        const Context context(cairo_create(surface.get()), cairo_destroy);
        constexpr double pixels_per_mm = 32;
        set_chart1_font(context.get(), pixels_per_mm);
        cairo_font_extents_t font{};
        cairo_text_extents_t caps{};
        cairo_font_extents(context.get(), &font);
        cairo_text_extents(context.get(), "H", &caps);
        return Chart1FontMetrics{static_cast<float>(caps.height / pixels_per_mm),
                                 static_cast<float>(font.ascent / pixels_per_mm),
                                 static_cast<float>(font.descent / pixels_per_mm)};
    }();
    return metrics;
}

std::vector<Chart1Glyph> make_chart1_glyphs(int raster_pixels_per_mm, std::uint32_t normal_color,
                                           std::uint32_t magenta_color) {
    if (raster_pixels_per_mm < 1 || raster_pixels_per_mm > 64) {
        throw std::invalid_argument("Invalid raster scale for Chart 1 text");
    }

    const Surface font_surface(cairo_image_surface_create(CAIRO_FORMAT_A8, 1, 1), cairo_surface_destroy);
    const Context font_context(cairo_create(font_surface.get()), cairo_destroy);
    set_chart1_font(font_context.get(), raster_pixels_per_mm);

    std::vector<Chart1Glyph> glyphs;
    glyphs.reserve(chart1_glyph_count);
    const auto rasterize = [&](char32_t code, float rasterScale = 1) {
        char text[7]{};
        g_unichar_to_utf8(code, text);

        cairo_text_extents_t extents{};
        cairo_text_extents(font_context.get(), text, &extents);
        // Transparent padding keeps antialiased ink inside the glyph viewport.
        constexpr int padding = 2;
        const auto left = static_cast<int>(std::floor(extents.x_bearing)) - padding;
        const auto top = static_cast<int>(std::floor(extents.y_bearing)) - padding;
        const auto width = static_cast<int>(std::ceil(extents.x_bearing + extents.width)) + padding - left;
        const auto height = static_cast<int>(std::ceil(extents.y_bearing + extents.height)) + padding - top;
        const Surface surface(cairo_image_surface_create(CAIRO_FORMAT_A8, width, height), cairo_surface_destroy);
        const Context context(cairo_create(surface.get()), cairo_destroy);
        cairo_set_scaled_font(context.get(), cairo_get_scaled_font(font_context.get()));
        cairo_set_source_rgba(context.get(), 1, 1, 1, 1);
        cairo_move_to(context.get(), -left, -top);
        cairo_show_text(context.get(), text);
        check_cairo(cairo_status(context.get()));
        cairo_surface_flush(surface.get());

        const auto* alpha = cairo_image_surface_get_data(surface.get());
        const auto stride = cairo_image_surface_get_stride(surface.get());
        Chart1Glyph glyph{code, width, height, -left, -top, static_cast<float>(extents.x_advance), false,
                          std::vector<std::uint8_t>(static_cast<std::size_t>(width) * height * 4)};
        for (int y = 0; y < height; ++y) {
            for (int x = 0; x < width; ++x) {
                auto* pixel = glyph.rgba.data() + (static_cast<std::size_t>(y) * width + x) * 4;
                pixel[0] = static_cast<std::uint8_t>(normal_color);
                pixel[1] = static_cast<std::uint8_t>(normal_color >> 8U);
                pixel[2] = static_cast<std::uint8_t>(normal_color >> 16U);
                pixel[3] = alpha[y * stride + x];
            }
        }

        glyph.raster_scale = rasterScale;
        auto magenta = glyph;
        magenta.magenta = true;
        for (std::size_t pixel = 0; pixel < magenta.rgba.size(); pixel += 4) {
            magenta.rgba[pixel] = static_cast<std::uint8_t>(magenta_color);
            magenta.rgba[pixel + 1] = static_cast<std::uint8_t>(magenta_color >> 8U);
            magenta.rgba[pixel + 2] = static_cast<std::uint8_t>(magenta_color >> 16U);
        }
        glyphs.push_back(std::move(glyph));
        glyphs.push_back(std::move(magenta));
    };
    for (auto range : chart1_ranges) {
        for (auto code = range.first; code <= range.last; ++code) rasterize(code);
    }
    // Keep the on-screen em size identical while limiting atlas memory.
    selectJapaneseFont(font_context.get());
    cairo_set_font_size(font_context.get(), chart1_reference_text_mm * raster_pixels_per_mm * japanese_raster_scale);
    for (const auto code : japanese_glyphs) rasterize(code, japanese_raster_scale);
    return glyphs;
}

} // namespace chart
