/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "core/chart.hpp"
#include "enc/native_portrayal_options.hpp"
#include "enc/tile_spool.hpp"
#include "portrayal/palette.hpp"
#include "portrayal/portrayal_settings.hpp"

#include <cstdint>
#include <filesystem>
#include <memory>
#include <stop_token>
#include <string_view>
#include <vector>

namespace chart {

class AreaGeometryCache;
struct ChartDataset;
struct ChartRecordSource;

// Download the pinned IHO catalogue if it is missing, then build its compiled
// rules and every palette's atlas in the cache. Later runs then need no
// network access for portrayal. Returns the number of atlases built.
int prepareCatalogue(const std::filesystem::path& cacheDirectory, const std::filesystem::path& catalogue,
                     bool offline, std::stop_token stop = {});

// The display color of each palette token in catalogue chart vertices.
std::vector<std::uint32_t> paletteTokenColors(const PaletteColors& palette);

// Read a palette's symbol atlas from the prepared catalogue, building it from a
// catalogue ZIP already on disk if needed. It never downloads. Charts keep
// palette tokens, so showing this atlas changes the palette of loaded charts.
std::shared_ptr<const SymbolAtlas> loadSymbolAtlas(const std::filesystem::path& cacheDirectory,
                                                   const std::filesystem::path& catalogue, ChartPalette palette);

// One verified atlas is shared by the prepared cells in an application session.
class CatalogueCompiler {
public:
    CatalogueCompiler(const std::filesystem::path& cacheDirectory,
                      const std::filesystem::path& catalogue, bool offline, ChartPalette palette,
                      std::stop_token stop);
    ~CatalogueCompiler();

    // Vertex colors are palette tokens, which the renderer resolves.
    Chart compile(const std::filesystem::path& base, const PortrayalSettings& settings,
                  std::stop_token stop, const NativePortrayalOptions& portrayal,
                  const ChartDataset* ingested = nullptr) const;
    Chart compileStreamed(const std::filesystem::path& base, const PortrayalSettings& settings,
                          std::stop_token stop, const NativePortrayalOptions& portrayal,
                          const ChartRecordSource& records, const std::filesystem::path& stagingDirectory,
                          const TileSink& sink, AreaGeometryCache* areaGeometry = nullptr) const;
    [[nodiscard]] std::shared_ptr<const SymbolAtlas> atlas() const;
    [[nodiscard]] std::string_view layoutDigest() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace chart
