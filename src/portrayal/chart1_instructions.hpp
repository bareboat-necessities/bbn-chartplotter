/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

struct _cairo;

namespace chart {

inline constexpr float chart1_reference_text_mm = 3.51F;
// Bounded DejaVu Sans repertoire shared by Vulkan and PDF. Each code
// has two ink variants. Keep these ranges sorted and disjoint.
struct Chart1Range { char32_t first, last; };
inline constexpr Chart1Range chart1_ranges[]{
    {U' ', U'~'}, {0x00a1, 0x017f},        // Latin-1 and Latin Extended-A
    {0x018f, 0x018f}, {0x01cd, 0x01dc}, {0x01e4, 0x01ef}, {0x01fa, 0x01ff},
    {0x0218, 0x021b}, {0x0259, 0x0259}, {0x02bc, 0x02bc},
    {0x0300, 0x030c}, {0x0326, 0x0328},  // remaining combining marks after NFC
    {0x0384, 0x038a}, {0x038c, 0x038c}, {0x038e, 0x03a1}, {0x03a3, 0x03ce},
    {0x0400, 0x045f}, {0x048a, 0x0525},  // Cyrillic, including regional alphabets
    {0x0531, 0x0556}, {0x0559, 0x055f}, {0x0561, 0x0587}, {0x0589, 0x058a},
    {0x060c, 0x060c}, {0x061b, 0x061b}, {0x061f, 0x061f}, // Arabic punctuation
    {0x0621, 0x063a}, {0x0640, 0x0655}, {0x0657, 0x0657}, {0x065a, 0x065a},
    {0x0660, 0x0670}, {0x06f0, 0x06f9},  // digits, separators and marks
    {0x10d0, 0x10fc},                     // Georgian Mkhedruli
    {0x1e02, 0x1e03}, {0x1e0a, 0x1e0b}, {0x1e1e, 0x1e1f},
    {0x1e24, 0x1e25}, {0x1e36, 0x1e37},  // Asturian Ḥ, Ḷ and lowercase forms
    {0x1e40, 0x1e41},
    {0x1e56, 0x1e57}, {0x1e60, 0x1e61}, {0x1e6a, 0x1e6b}, {0x1e80, 0x1e85},
    {0x1e9e, 0x1e9e}, {0x1ef2, 0x1ef3},
    {0x2010, 0x2015}, {0x2018, 0x201f}, {0x2022, 0x2022}, {0x2026, 0x2026}, {0x2032, 0x2033},
    {U'€', U'€'}, {0x2116, 0x2116}, {U'↔', U'↔'}, {U'∞', U'∞'},
    {0xfe80, 0xfefc}                      // Arabic joining forms and lam-alef ligatures
};

// Index only the required CJK glyphs. A dense Han range in two ink
// colors would exceed the texture budget on small devices.
inline constexpr std::u32string_view japanese_glyphs =
#include "portrayal/japanese_glyphs.inc"
;
inline constexpr float japanese_raster_scale = 0.6F;
inline constexpr std::size_t chart1_glyph_count = [] {
    std::size_t count = japanese_glyphs.size();
    for (auto range : chart1_ranges) count += range.last - range.first + 1;
    return 2 * count;
}();

constexpr bool chart1_glyph_supported(char32_t code) {
    if (code >= japanese_glyphs.front() && code <= japanese_glyphs.back() &&
        std::binary_search(japanese_glyphs.begin(), japanese_glyphs.end(), code)) return true;
    for (auto range : chart1_ranges) {
        if (code < range.first) return false;
        if (code <= range.last) return true;
    }
    return false;
}

std::u32string chart1_label_codes(std::string_view text);

struct Chart1PointInstruction {
    std::string symbol;
    std::string text;
    float rotation_degrees{};
    float offset_x_mm{};
    float offset_y_mm{};
    float text_body_mm{chart1_reference_text_mm};
    unsigned horizontal_justification{3}; // 1 centre, 2 right, 3 left.
    unsigned vertical_justification{1};   // 1 bottom, 2 centre, 3 top.
    bool magenta{};
    bool s52_text{};
};

std::vector<Chart1PointInstruction> parse_chart1_point_instructions(std::string_view instructions,
                                                                    bool s52_text = true);

struct Chart1FontMetrics {
    float cap_height_mm;
    float ascent_mm;
    float descent_mm;
};

void set_chart1_font(_cairo* context, double pixels_per_mm);
const Chart1FontMetrics& chart1_font_metrics();

struct Chart1Glyph {
    char32_t code;
    int width;
    int height;
    int baseline_x;
    int baseline_y;
    float advance;
    bool magenta;
    std::vector<std::uint8_t> rgba;
    float raster_scale{1};
};

std::vector<Chart1Glyph> make_chart1_glyphs(int raster_pixels_per_mm, std::uint32_t normal_color,
                                           std::uint32_t magenta_color);

} // namespace chart
