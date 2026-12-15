/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "portrayal/chart1_instructions.hpp"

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

    const auto glyphs = make_chart1_glyphs(8, 0, 0xff00ff);
    require(glyphs.size() == chart1_glyph_count, "glyph count mismatch");
    std::set<std::pair<char32_t, bool>> unique;
    std::size_t bytes = 0;
    for (const auto& glyph : glyphs) {
        require(chart1_glyph_supported(glyph.code), "lookup and rasterization disagree");
        require(unique.emplace(glyph.code, glyph.magenta).second, "overlapping ranges");
        bytes += glyph.rgba.size();
        if (glyph.code == U' ' || label.find(glyph.code) == label.npos) continue;
        bool ink = false;
        for (std::size_t i = 3; i < glyph.rgba.size(); i += 4) ink |= glyph.rgba[i] != 0;
        require(ink && glyph.advance > 0, "invisible chart letter");
    }
    for (const auto code : label) {
        require(unique.contains({code, true}) && unique.contains({code, false}), "missing ink variant");
    }
    std::cout << glyphs.size() << " glyphs, " << bytes << " raster bytes\n";
}
