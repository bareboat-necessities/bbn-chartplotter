/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include <filesystem>
#include <string_view>
#include <vector>

namespace chart {

inline constexpr std::string_view chart1_url =
    "https://iho.int/uploads/user/Services%20and%20Standards/ENCWG/ENCWG5/"
    "ENCWG5_2020_4.2C_AU_ECDISChart1_PL_4.0.3.zip";

// Download over HTTPS and publish the completed file atomically.
void download_file(std::string_view url, const std::filesystem::path& destination);

// ZIP exchange sets are extracted to immutable directories so numbered S-57
// updates stay next to their base cells. A local .000 can also be opened directly.
std::vector<std::filesystem::path> prepare_enc_sources(
    const std::filesystem::path& input, const std::filesystem::path& source_cache);
std::filesystem::path prepare_enc_source(
    const std::filesystem::path& input, const std::filesystem::path& source_cache);
std::vector<std::filesystem::path> download_enc_sources(
    std::string_view url, const std::filesystem::path& source_cache, bool refresh = false, bool offline = false);
std::filesystem::path download_enc_url(
    std::string_view url, const std::filesystem::path& source_cache, bool refresh = false, bool offline = false);
std::filesystem::path download_noaa_cell(
    std::string_view cell, const std::filesystem::path& source_cache, bool refresh = false, bool offline = false);

}  // namespace chart
