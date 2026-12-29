/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "portrayal/palette.hpp"
#include "portrayal/portrayal_settings.hpp"
#include "portrayal/scene.hpp"

#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <unordered_map>

namespace chart {

// Lower ranks are more dangerous. Empty for features other than hazards.
[[nodiscard]] std::optional<float> classifyHazardRank(const EncPoint& point);
[[nodiscard]] VisibilityMetadata classifyPointVisibility(const EncPoint& point, float compilationScale,
                                                          unsigned usageBand, bool inland);

inline constexpr std::string_view portrayal_cache_version = "s101-2.1.0-atlas-v13";
inline constexpr std::string_view portrayal_catalogue_url =
    "https://registry.iho.int/cmm/downLoad.do?idx=1138";
inline constexpr std::string_view portrayal_catalogue_sha256 =
    "33cd0ac8bb883eb4484ab8c7e538f6701247e28ce02abd45326d50412bbbce6c";

void download_official_portrayal_bundle(const std::filesystem::path& destination, std::stop_token stop = {});

struct AtlasSymbol {
    float width;
    float height;
    float anchor_x;
    float anchor_y;
    float u0;
    float v0;
    float u1;
    float v1;
    float advance{};
};

struct PreparedCatalogue;

struct PortrayalAtlas {
    AtlasImage image;
    std::unordered_map<std::string, AtlasSymbol> symbols;
    std::filesystem::path catalogue;
    // Set when the atlas came from load_portrayal_atlas: the extracted catalogue
    // files and compiled rules, so portrayal never reopens the ZIP.
    std::shared_ptr<const PreparedCatalogue> prepared;
    std::string digest;
    std::string layout_digest;
    bool cache_hit{};
    ChartPalette palette{ChartPalette::day};
    PaletteColors colors;
};

struct MappingStats {
    std::size_t mapped_points{};
    std::size_t unsupported_points{};
    std::size_t rule_errors{};
    std::size_t missing_symbols{};
    std::size_t sounding_labels{};
};

// Load the symbol atlas of a palette. The first run downloads the pinned IHO
// catalogue (unless a local copy is given), verifies it, and caches the
// extracted rules, compiled Lua bytecode and atlas. Later runs read only those
// caches: they neither go online nor reopen the catalogue ZIP.
PortrayalAtlas load_portrayal_atlas(const std::filesystem::path& cache_directory,
                                    const std::filesystem::path& local_catalogue = {},
                                    bool offline = false, ChartPalette palette = ChartPalette::day);

bool current_portrayal_cache_file(std::string_view name);

// Download and prepare everything portrayal needs, for every palette, so that
// later runs can work offline from the cache alone. Returns the number of
// atlases built (the rest were already cached). A stop request skips the rest.
int prepare_portrayal_catalogue(const std::filesystem::path& cache_directory,
                                const std::filesystem::path& local_catalogue = {}, bool offline = false,
                                std::stop_token stop = {});

inline bool isDepthPortrayalSymbol(std::string_view symbol) {
    return symbol.starts_with("SOUNDS") || symbol.starts_with("SOUNDG") || symbol.starts_with("SAFCON");
}

class S101GeometryPortrayal {
public:
    S101GeometryPortrayal(std::shared_ptr<const PreparedCatalogue> catalogue, const PortrayalSettings& settings);
    ~S101GeometryPortrayal();

    void set_safety_contour(double depth);
    std::vector<std::string> commands(const EncPoint& feature, int primitive,
                                      std::optional<SoundingUnit> depthUnit = {}, bool* usesDepth = nullptr);

private:
    struct Implementation;
    std::unique_ptr<Implementation> implementation_;
};

enum class TopmarkResolution { resolveInScene, preResolved };

// A Chart No. 1 label and the obstacles attached to its source mark. Native
// preparation can stage these independently of the emitted symbol instances.
struct ChartOneLabel {
    ChartBounds pixels;
    Point anchor;
    float worldUnitsPerPixel{};
    std::optional<Point> lightRayEnd{};
    std::optional<ChartBounds> lightFlare{};
    std::uint64_t sourceOrder{};
    float rank{};
    std::uint8_t order{};
    bool movable{};
    bool paperCaption{};
};

struct ChartOnePlacement {
    ChartBounds bounds;
    float offsetY{};
};

using ChartOneLabelSink = std::function<std::int64_t(const ChartOneLabel&)>;
struct ChartOneLabelOutput {
    const ChartOneLabelSink& save;
    // Kept alongside the bounded symbol batch so the PDF scene representation
    // has no knowledge of temporary SQLite records.
    std::vector<std::int64_t>& ids;
};

ChartOnePlacement placeChartOneLabel(const ChartOneLabel& label, float compilationScale,
                                    const std::function<bool(ChartBounds)>& overlaps);

MappingStats portray(EncScene& scene, const PortrayalAtlas& atlas,
                     std::vector<SymbolInstance>& symbols, const PortrayalSettings& settings, bool chart1,
                     bool runtimeLayers = false, std::vector<std::uint64_t>* triangleSources = nullptr,
                     TopmarkResolution topmarkResolution = TopmarkResolution::resolveInScene,
                     const ChartOneLabelOutput* chartOneLabels = nullptr);

} // namespace chart
