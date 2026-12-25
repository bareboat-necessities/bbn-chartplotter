/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "enc/feature_model.hpp"

#include <string>
#include <string_view>
#include <vector>

namespace chart::native_enc_detail {

// How the chart draws an OpenStreetMap object that has no S-101 class.
struct CommunityMark {
    std::vector<std::string_view> symbols; // Side by side, such as the boards of one post.
    std::string caption;                   // A value or kind, drawn without the object's name.
    std::string_view stroke;               // Style of a line and of the mapped edge of an area.
    std::string_view fill;                 // Palette token of an area, or empty.
    float opacity{1};
    bool geographic{};                     // A named place. Others keep their name at harbour scale.
    bool beside{};                         // Moves next to the mark of a structure that carries it.
    bool onStructure{true};                // Drawn also when it is one part of a structure.
};

// Every extension class yields something to draw, including unknown ones.
CommunityMark communityMark(std::string_view type, const ChartFeature& feature);

} // namespace chart::native_enc_detail
