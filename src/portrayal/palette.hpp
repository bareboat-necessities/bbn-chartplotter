#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <string_view>
#include <unordered_map>

namespace chart {

enum class ChartPalette { day, dusk, night };

std::string_view palette_name(ChartPalette palette);

class PaletteColors {
public:
    PaletteColors() = default;
    PaletteColors(std::string_view day_stylesheet, std::string_view selected_stylesheet);

    // Named colors preserve distinctions between tokens that have the same DAY RGB.
    [[nodiscard]] std::uint32_t color(std::string_view token) const;
    [[nodiscard]] std::uint32_t from_day(std::uint32_t rgba) const;

private:
    using NamedColors = std::map<std::string, std::uint32_t, std::less<>>;
    static NamedColors parse(std::string_view stylesheet);

    NamedColors named_;
    std::unordered_map<std::uint32_t, std::uint32_t> from_day_;
};

} // namespace chart
