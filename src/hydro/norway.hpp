#pragma once
#include "hydro/hydro.hpp"

namespace chart::hydro {
std::vector<Station> norwegianStations(std::string_view xml);
std::vector<Sample> norwegianLevels(std::string_view xml, std::string_view station);
std::string kartverket(const std::filesystem::path&, const Station*, Time, unsigned, std::stop_token);
}
