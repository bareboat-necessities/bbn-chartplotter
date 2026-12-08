#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace chart {

enum class ChartPalette { day, dusk, night };

std::string_view palette_name(ChartPalette palette);

class PaletteColors {
public:
    PaletteColors() = default;
    PaletteColors(std::string_view day_stylesheet, std::string_view selected_stylesheet);

    // Colors that stand for the palette's tokens rather than any palette's RGB.
    // Charts compiled with them serve every palette: resolve() then gives each
    // token the color of the palette that displays the chart.
    [[nodiscard]] static PaletteColors tokens(std::string_view day_stylesheet);

    // Named colors preserve distinctions between tokens that have the same DAY RGB.
    [[nodiscard]] std::uint32_t color(std::string_view token) const;
    [[nodiscard]] std::uint32_t from_day(std::uint32_t rgba) const;
    // Replaces a token color with this palette's color, keeping its alpha.
    // Any other color is returned unchanged.
    [[nodiscard]] std::uint32_t resolve(std::uint32_t rgba) const;

private:
    using NamedColors = std::map<std::string, std::uint32_t, std::less<>>;
    static NamedColors parse(std::string_view stylesheet);
    PaletteColors(const NamedColors& day, NamedColors selected);

    NamedColors named_;
    std::unordered_map<std::uint32_t, std::uint32_t> from_day_;
    std::vector<std::uint32_t> by_token_; // This palette's color for each token, in name order.
};

} // namespace chart
