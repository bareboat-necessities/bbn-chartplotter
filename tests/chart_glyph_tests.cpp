/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "portrayal/chart1_instructions.hpp"
#ifdef _WIN32
#include "platform/files.hpp"
#endif

#include <algorithm>
#include <iostream>
#include <set>
#include <stdexcept>

namespace {
void require(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}
}

int main() {
    using namespace chart;
#ifdef _WIN32
    platform::initializeRuntime();
#endif
    const auto label = chart1_label_codes(
        "Ладожское озеро Нева Київ Ўж Гданьск Łódź Gdańsk Șț Øresund Βόλος İzmir Åland ბათუმი Սևան "
        "Luarca / Ḷḷuarca ↔ Viḷḷanuova Ḥḥ €");
    require(label == U"Ладожское озеро Нева Київ Ўж Гданьск Łódź Gdańsk Șț Øresund Βόλος İzmir Åland ბათუმი Սևան "
                     U"Luarca / Ḷḷuarca ↔ Viḷḷanuova Ḥḥ €",
            "European names lost glyphs");
    require(chart1_label_codes("L\u0323l\u0323uarca") == U"Ḷḷuarca", "decomposed Asturian spelling");
    require(chart1_label_codes("A\u030aland α\u0301 е\u0308") == U"Åland ά ё", "composed label");
    require(chart1_label_codes("X\t½°∞🚤") == U"X ½°∞?", "units, spaces and unsupported scalar");
    require(chart1_label_codes("Ł\xffZ") == U"Ł?Z", "invalid byte damaged adjacent letters");
    require(chart1_label_codes(std::string_view("Łódź", 4)) == U"Łó", "bounded UTF-8 input");
    // The Strait's OSM name is one mixed-direction label. Verify the actual
    // visual sequence including final, initial and medial joining forms.
    const auto strait = chart1_label_codes("Estrecho de Gibraltar / Détroit de Gibraltar / مضيق جبل طارق");
    require(strait == U"Estrecho de Gibraltar / Détroit de Gibraltar / "
                      U"\ufed5\ufead\ufe8e\ufec3 \ufede\ufe92\ufe9f \ufed6\ufef4\ufec0\ufee3",
            "Gibraltar label lost Arabic joining or reordered its Latin names");
    require(chart1_label_codes("لا") == U"\ufefb", "Lam-alef ligature left a placeholder");
    require(chart1_label_codes("مضيق 12 (A)") == U"(A) 12 \ufed6\ufef4\ufec0\ufee3",
            "Right-to-left label reversed numbers or parentheses");
    require(chart1_label_codes("برج ١٢") == U"١٢ \ufe9d\ufeae\ufe91", "Arabic-Indic digits out of order");

    constexpr auto japan = U"東京湾 横浜港 瀬戸内海 石垣市 フェリー みなと";
    require(chart1_label_codes("東京湾 横浜港 瀬戸内海 石垣市 フェリー みなと") == japan,
            "Japanese chart names were replaced before atlas lookup");
    require(chart1_label_codes("横\u200b浜・カ\u3099•港") == U"横浜・ガ•港", "Japanese name normalization");
    const auto glyphs = make_chart1_glyphs(8, 0, 0xff00ff);
    require(glyphs.size() == chart1_glyph_count, "glyph count mismatch");
    std::set<std::pair<char32_t, bool>> unique;
    std::size_t bytes = 0;
    for (const auto& glyph : glyphs) {
        require(chart1_glyph_supported(glyph.code), "lookup and rasterization disagree");
        require(unique.emplace(glyph.code, glyph.magenta).second, "overlapping ranges");
        bytes += glyph.rgba.size();
        if (glyph.code == U' ' || (label.find(glyph.code) == label.npos && strait.find(glyph.code) == strait.npos)) continue;
        bool ink = false;
        for (std::size_t i = 3; i < glyph.rgba.size(); i += 4) ink |= glyph.rgba[i] != 0;
        require(ink && glyph.advance > 0, "invisible chart letter");
    }
    for (const auto code : label) {
        require(unique.contains({code, true}) && unique.contains({code, false}), "missing ink variant");
    }
    // Distinct masks catch missing fonts even when Cairo draws a visible
    // replacement box. Exercise the same two ink variants as the GPU atlas.
    for (const bool magenta : {false, true}) {
        std::set<std::vector<std::uint8_t>> masks;
        for (const auto code : std::u32string_view(japan)) {
            if (code == U' ') continue;
            const auto found = std::ranges::find_if(glyphs, [&](const auto& glyph) {
                return glyph.code == code && glyph.magenta == magenta;
            });
            require(found != glyphs.end() && found->advance > 0, "Missing Japanese atlas entry");
            std::vector<std::uint8_t> alpha;
            for (std::size_t i = 3; i < found->rgba.size(); i += 4) alpha.push_back(found->rgba[i]);
            require(std::ranges::any_of(alpha, [](auto a) { return a != 0; }) &&
                    masks.insert(std::move(alpha)).second, "Blank or repeated Japanese glyph, check fonts-noto-cjk");
        }
    }
    std::cout << glyphs.size() << " glyphs, " << bytes << " raster bytes\n";
}
