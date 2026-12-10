/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "downloader/chart_provider.hpp"

namespace chart {

inline constexpr auto elwisCatalogueUrl = "https://www.elwis.de/DE/dynamisch/IENC/enc-dateien/ienc_feed.xml";
inline constexpr auto elwisTermsUrl = "https://www.elwis.de/DE/Service/Inland-ENC-der-WSV/GeoNutzV/GeoNutzV-node.html";
inline constexpr auto elwisProducer = "Wasserstraßen- und Schifffahrtsverwaltung des Bundes";
inline constexpr std::uint64_t elwisCatalogueBytes = 2ULL << 20;

[[nodiscard]] bool elwisCoverageIntersects(Bounds view);
struct ElwisPackage {
    std::string id;
    std::string version;
    std::string title;
    std::string url;
};

[[nodiscard]] std::vector<ElwisPackage> readElwisPackages(const std::filesystem::path& path,
                                                          std::stop_token stop = {});
[[nodiscard]] std::vector<ProviderCell> readElwisCatalogue(const std::filesystem::path& path,
                                                           std::stop_token stop = {});

} // namespace chart
