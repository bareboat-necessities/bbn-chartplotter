/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

// Vector PDF generator for S-57 charts portrayed with the S-101 catalogue.
#include "platform/files.hpp"
#include "charts/charts.hpp"
#include "downloader/enc_sources.hpp"
#include "pdf/chart_furniture_data.hpp"
#include "pdf/chart_reference_services.hpp"
#include "pdf/pdf_export.hpp"
#include "pdf/pdf_tide_tables.hpp"
#include "pdf/scene_cache.hpp"
#include "portrayal/chart1_patterns.hpp"
#include "portrayal/chart1_scene.hpp"
#include "portrayal/enc.hpp"
#include "portrayal/feature_info.hpp"
#include "portrayal/portrayal.hpp"
#include "portrayal/portrayal_dates.hpp"
#include "portrayal/portrayal_settings.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <iterator>
#include <limits>
#include <locale>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string_view>
#include <utility>

namespace fs = std::filesystem;

namespace chart {
namespace {

constexpr std::string_view overview_panel = "AA4C1XMS";
constexpr std::array<std::string_view, 14> chart1_panels{
    overview_panel, "AA5C1AB1", "AA5C1AB2", "AA5C1CDE", "AA5C1FOO", "AA5C1HIO", "AA5C1JKL",
    "AA5C1MNS", "AA5C1MOO", "AA5C1NOO", "AA5C1PRS", "AA5C1QO1", "AA5C1QO2", "AA5C1WOO",
};

std::string_view canonical_panel(std::string_view id) {
    if (id == "AA5C1F00") return "AA5C1FOO";
    if (id == "AA5C1Q01") return "AA5C1QO1";
    if (id == "AA5C1Q02") return "AA5C1QO2";
    if (id == "AA5C1W00") return "AA5C1WOO";
    return id;
}

struct PortrayalOverrides {
    std::optional<double> safety_depth;
    std::optional<double> safety_contour;
    std::optional<double> shallow_contour;
    std::optional<double> deep_contour;
    std::optional<bool> two_shades;
    std::optional<bool> shallow_pattern;
    std::optional<bool> show_contour_labels;
    std::optional<bool> simplified_symbols;
    std::optional<bool> plain_boundaries;
    std::optional<bool> data_quality;
    std::optional<bool> shallow_water_dangers;
    std::optional<PortrayalDateRange> date_range;
};

struct Options {
    enum class Source { chart1, noaa, local, url };
    enum class PdfLayout { chart, paper, furniture_reference };
    Source source = Source::chart1;
    std::string input;
    std::string panel;
    std::string feature_info;
    fs::path cache;
    fs::path catalogue;
    fs::path chart1_archive;
    fs::path pdf;
    fs::path tide_stations;
    PdfLayout pdf_layout{PdfLayout::chart};
    std::optional<EncOrigin> magnetic_point;
    ChartPalette palette{ChartPalette::day};
    PortrayalOverrides portrayal;
    double pdf_scale{};
    bool refresh{};
    bool offline{};
    bool prepare_only{};
    bool prepare_catalogue{};
    bool list_panels{};
    bool pdf_tables{};
    std::optional<bool> pdf_grid;
    bool help{};
};

constexpr std::string_view usage = R"(Usage: chart-pdf [source] action [options]

Sources
  --chart1              Full IHO S-57 ECDIS Chart 1 (default)
  --cell NOAA_ID        NOAA S-57 ENC, for example US1GLBCF or US5BOSCD
  --enc FILE            Local S-57 .000 or ZIP containing one S-57 cell
  --url HTTPS_URL       Remote S-57 single-cell exchange-set ZIP

Actions
  --pdf FILE            Export the selected chart as a vector PDF
  --prepare-only        Build or check the scene cache without writing a PDF
  --list-panels         List available ECDIS Chart 1 cell IDs
  --feature-info ACRONYM
                        List chart features and attributes of this S-57 class
  --prepare-catalogue   Download the IHO portrayal catalogue once, compile its Lua
                        rules and build the atlas of every palette.
                        Later runs need no network access for portrayal.

Options
  --panel ID            Open one cell of ECDIS Chart 1, including its overview
  --chart1-archive ZIP  Use a local, complete S-57 Chart 1 exchange set
  --catalogue FILE      Use a local copy of the pinned IHO portrayal ZIP
  --cache-dir DIR       Override $XDG_CACHE_HOME/chartplotter, shared with the chartplotter
  --offline             Use previously downloaded archives
  --refresh             Retrieve a fresh copy of the selected remote chart
  --pdf-scale N         Export at 1:N scale, for example 14000 for a Chart 1 detail
  --pdf-layout MODE     chart (default), paper (chart with compass and datum notes),
                        or furniture-reference (standalone Chart No. 1 examples)
  --pdf-grid on|off     Draw latitude and longitude lines and a scale frame around
                        the chart (default on)
  --pdf-magnetic-point LAT,LON
                        Use the nearest encoded magnetic point in a paper PDF
  --pdf-tables          Add encoded tide and marina tables and caution notes to a paper PDF
  --pdf-tide-stations CSV
                        Add source-supplied station datum and height rows to a paper PDF
  --palette NAME        S-101 day, dusk or night palette (default: day)
  -h, --help            Show this help

Portrayal
  --safety-depth M       Sounding threshold in metres
  --safety-contour M     Safety contour in metres
  --shallow-contour M    Shallow contour in metres for four-shade display
  --deep-contour M       Deep contour in metres for four-shade display
  --depth-shades 2|4     Number of water depth shades (default 4)
  --shallow-pattern on|off
                        Show the S-101 pattern in shoal areas
  --contour-labels on|off
                        Show depth contour labels
  --symbols traditional|simplified
                        Choose the point-symbol style
  --boundaries symbolized|plain
                        Choose the area boundary style
  --data-quality on|off
                        Show bathymetric data quality
  --shallow-water-dangers on|off
                        Use isolated-danger symbols for hazards in shallow water
  --date-range YYYY-MM-DD,YYYY-MM-DD
                        Display date-dependent features active in the inclusive range
)";

double depth_metres(std::string_view arg, std::string_view value) {
    double metres{};
    const auto [end, error] = std::from_chars(value.data(), value.data() + value.size(), metres);
    if (error != std::errc{} || end != value.data() + value.size() ||
        !std::isfinite(metres) || metres < 0 || metres > 1.0e8) {
        throw std::invalid_argument(std::string(arg) + " requires a depth between 0 and 100000000 metres");
    }
    return metres == 0 ? 0.0 : metres;
}

EncOrigin parse_magnetic_point(std::string_view value) {
    const auto comma = value.find(',');
    const auto parse = [](std::string_view coordinate, double limit) -> std::optional<double> {
        if (coordinate.empty()) return {};
        double degrees{};
        const auto [end, error] = std::from_chars(coordinate.data(), coordinate.data() + coordinate.size(), degrees);
        if (error != std::errc{} || end != coordinate.data() + coordinate.size() || !(std::abs(degrees) <= limit)) {
            return {};
        }
        return degrees;
    };
    if (comma != std::string_view::npos) {
        const auto latitude = parse(value.substr(0, comma), 90);
        const auto longitude = parse(value.substr(comma + 1), 180);
        if (latitude && longitude) return {*longitude, *latitude};
    }
    throw std::invalid_argument("--pdf-magnetic-point requires signed decimal degrees LAT,LON");
}

bool parse_switch(std::string_view arg, std::string_view value, std::string_view enabled, std::string_view disabled) {
    if (value == enabled) return true;
    if (value == disabled) return false;
    throw std::invalid_argument(std::string(arg) + " requires " + std::string(enabled) + " or " + std::string(disabled));
}

PortrayalDateRange parse_date_range(std::string_view value) {
    const auto split = value.find(',');
    if (split != std::string_view::npos) {
        const auto first = parse_portrayal_date(value.substr(0, split));
        const auto last = parse_portrayal_date(value.substr(split + 1));
        if (first && last && *first <= *last) {
            return {*first, *last};
        }
    }
    throw std::invalid_argument("--date-range requires two dates as YYYY-MM-DD,YYYY-MM-DD in chronological order");
}

PortrayalSettings portrayal_settings(const PortrayalOverrides& overrides, bool chart_one) {
    PortrayalSettings settings;
    settings.chart_one = chart_one;
    settings.safety_depth = overrides.safety_depth.value_or(chart_one ? 8.0 : settings.safety_depth);
    settings.safety_contour = overrides.safety_contour.value_or(chart_one ? 10.0 : settings.safety_contour);
    settings.shallow_contour = overrides.shallow_contour.value_or(std::min(settings.shallow_contour, settings.safety_contour));
    settings.deep_contour = overrides.deep_contour.value_or(std::max(settings.deep_contour, settings.safety_contour));
    settings.two_shades = overrides.two_shades.value_or(settings.two_shades);
    settings.shallow_pattern = overrides.shallow_pattern.value_or(false);
    settings.show_contour_labels = overrides.show_contour_labels.value_or(chart_one);
    settings.simplified_symbols = overrides.simplified_symbols.value_or(!chart_one);
    settings.plain_boundaries = overrides.plain_boundaries.value_or(!chart_one);
    settings.data_quality = overrides.data_quality;
    settings.shallow_water_dangers = overrides.shallow_water_dangers.value_or(false);
    settings.date_range = overrides.date_range;
    if (!settings.two_shades &&
        (settings.shallow_contour > settings.safety_contour || settings.safety_contour > settings.deep_contour)) {
        throw std::invalid_argument("four depth shades require shallow contour <= safety contour <= deep contour");
    }
    return settings;
}

std::string portrayal_cache_suffix(const PortrayalSettings& settings) {
    std::ostringstream out;
    out.imbue(std::locale::classic());
    out.precision(std::numeric_limits<double>::max_digits10);
    out << ':' << settings.safety_depth << ':' << settings.safety_contour
        << ':' << settings.shallow_contour << ':' << settings.deep_contour
        << ':' << settings.two_shades << settings.shallow_pattern << settings.show_contour_labels
        << settings.simplified_symbols << settings.plain_boundaries << settings.chart_one
        << settings.shallow_water_dangers << settings.paper_isogonics << settings.paper_annotations
        << ':' << (settings.data_quality ? (*settings.data_quality ? "on" : "off") : "default");
    if (settings.date_range) {
        out << ':' << settings.date_range->first.time_since_epoch().count()
            << ',' << settings.date_range->last.time_since_epoch().count();
    }
    return std::move(out).str();
}

Options parse_options(int argc, char** argv) {
    Options options;
    bool source_set = false;
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg{argv[i]};
        const auto value = [&]() -> std::string_view {
            if (++i >= argc || std::string_view(argv[i]).empty() || std::string_view(argv[i]).starts_with("--")) {
                throw std::invalid_argument("missing value for " + std::string(arg));
            }
            return argv[i];
        };
        const auto select = [&](Options::Source source) {
            if (source_set) {
                throw std::invalid_argument("select one of --chart1, --cell, --enc and --url");
            }
            source_set = true;
            options.source = source;
        };

        if (arg == "--chart1") {
            select(Options::Source::chart1);
        } else if (arg == "--cell" || arg == "--enc" || arg == "--url") {
            select(arg == "--cell" ? Options::Source::noaa :
                   arg == "--enc" ? Options::Source::local : Options::Source::url);
            options.input = value();
        } else if (arg == "--panel") {
            options.panel = canonical_panel(value());
        } else if (arg == "--chart1-archive") {
            options.chart1_archive = value();
        } else if (arg == "--list-panels") {
            options.list_panels = true;
        } else if (arg == "--catalogue") {
            options.catalogue = value();
        } else if (arg == "--cache-dir") {
            options.cache = value();
        } else if (arg == "--offline") {
            options.offline = true;
        } else if (arg == "--refresh") {
            options.refresh = true;
        } else if (arg == "--prepare-only") {
            options.prepare_only = true;
        } else if (arg == "--prepare-catalogue") {
            options.prepare_catalogue = true;
        } else if (arg == "--pdf") {
            options.pdf = value();
        } else if (arg == "--pdf-layout") {
            const auto layout = value();
            if (layout == "chart") options.pdf_layout = Options::PdfLayout::chart;
            else if (layout == "paper") options.pdf_layout = Options::PdfLayout::paper;
            else if (layout == "furniture-reference") options.pdf_layout = Options::PdfLayout::furniture_reference;
            else throw std::invalid_argument("--pdf-layout requires chart, paper or furniture-reference");
        } else if (arg == "--pdf-magnetic-point") {
            options.magnetic_point = parse_magnetic_point(value());
        } else if (arg == "--pdf-grid") {
            options.pdf_grid = parse_switch(arg, value(), "on", "off");
        } else if (arg == "--pdf-tables") {
            options.pdf_tables = true;
        } else if (arg == "--pdf-tide-stations") {
            options.tide_stations = value();
        } else if (arg == "--pdf-scale") {
            const auto scale = value();
            const auto [end, error] = std::from_chars(scale.data(), scale.data() + scale.size(), options.pdf_scale);
            if (error != std::errc{} || end != scale.data() + scale.size() ||
                !std::isfinite(options.pdf_scale) || options.pdf_scale <= 0) {
                throw std::invalid_argument("--pdf-scale requires a positive scale denominator");
            }
        } else if (arg == "--palette") {
            const auto name = value();
            if (name == "day") {
                options.palette = ChartPalette::day;
            } else if (name == "dusk") {
                options.palette = ChartPalette::dusk;
            } else if (name == "night") {
                options.palette = ChartPalette::night;
            } else {
                throw std::invalid_argument("--palette requires day, dusk or night");
            }
        } else if (arg == "--safety-depth") {
            options.portrayal.safety_depth = depth_metres(arg, value());
        } else if (arg == "--safety-contour") {
            options.portrayal.safety_contour = depth_metres(arg, value());
        } else if (arg == "--shallow-contour") {
            options.portrayal.shallow_contour = depth_metres(arg, value());
        } else if (arg == "--deep-contour") {
            options.portrayal.deep_contour = depth_metres(arg, value());
        } else if (arg == "--depth-shades") {
            options.portrayal.two_shades = parse_switch(arg, value(), "2", "4");
        } else if (arg == "--shallow-pattern") {
            options.portrayal.shallow_pattern = parse_switch(arg, value(), "on", "off");
        } else if (arg == "--contour-labels") {
            options.portrayal.show_contour_labels = parse_switch(arg, value(), "on", "off");
        } else if (arg == "--symbols") {
            options.portrayal.simplified_symbols = parse_switch(arg, value(), "simplified", "traditional");
        } else if (arg == "--boundaries") {
            options.portrayal.plain_boundaries = parse_switch(arg, value(), "plain", "symbolized");
        } else if (arg == "--data-quality") {
            options.portrayal.data_quality = parse_switch(arg, value(), "on", "off");
        } else if (arg == "--shallow-water-dangers") {
            options.portrayal.shallow_water_dangers = parse_switch(arg, value(), "on", "off");
        } else if (arg == "--date-range") {
            options.portrayal.date_range = parse_date_range(value());
        } else if (arg == "--feature-info") {
            options.feature_info = value();
        } else if (arg == "--help" || arg == "-h") {
            options.help = true;
        } else {
            throw std::invalid_argument("unrecognized option " + std::string(arg));
        }
    }

    if ((!options.panel.empty() || options.list_panels || !options.chart1_archive.empty()) &&
        options.source != Options::Source::chart1) {
        throw std::invalid_argument("--panel, --list-panels and --chart1-archive apply only to ECDIS Chart 1");
    }
    if (options.refresh && options.offline) {
        throw std::invalid_argument("--offline and --refresh are mutually exclusive");
    }
    if (!options.help && options.pdf.empty() && !options.prepare_only && !options.list_panels &&
        options.feature_info.empty() && !options.prepare_catalogue) {
        throw std::invalid_argument("choose --pdf, --prepare-only, --list-panels, --feature-info or "
                                    "--prepare-catalogue (see --help)");
    }
    if (!options.pdf.empty() && (options.prepare_only || options.list_panels)) {
        throw std::invalid_argument("--pdf is mutually exclusive with --prepare-only and --list-panels");
    }
    if (options.pdf_scale != 0 && options.pdf.empty()) {
        throw std::invalid_argument("--pdf-scale requires --pdf");
    }
    if (options.pdf_layout != Options::PdfLayout::chart && options.pdf.empty()) {
        throw std::invalid_argument("--pdf-layout requires --pdf");
    }
    if (options.pdf_grid && options.pdf.empty()) {
        throw std::invalid_argument("--pdf-grid requires --pdf");
    }
    if ((options.magnetic_point || options.pdf_tables || !options.tide_stations.empty()) &&
        options.pdf_layout != Options::PdfLayout::paper) {
        throw std::invalid_argument("magnetic point selection and supplemental tables require --pdf-layout paper");
    }
    if (options.pdf_layout == Options::PdfLayout::furniture_reference &&
        (source_set || !options.panel.empty() || !options.chart1_archive.empty() || options.pdf_scale != 0 ||
         options.pdf_grid)) {
        throw std::invalid_argument("the furniture-reference PDF uses its own examples and page scale");
    }
    if (!options.feature_info.empty() &&
        (!options.pdf.empty() || options.prepare_only || options.list_panels)) {
        throw std::invalid_argument("--feature-info is mutually exclusive with --pdf, --prepare-only and --list-panels");
    }
    if (options.prepare_catalogue && (source_set || !options.pdf.empty() || options.prepare_only ||
                                      options.list_panels || !options.feature_info.empty())) {
        throw std::invalid_argument("--prepare-catalogue takes no chart source and is mutually exclusive with "
                                    "--pdf, --prepare-only, --list-panels and --feature-info");
    }
    if (!options.help && options.cache.empty() && options.pdf_layout != Options::PdfLayout::furniture_reference) {
        options.cache = defaultCacheDirectory();
    }
    return options;
}

std::vector<fs::path> select_cells(const Options& options) {
    const auto source_cache = options.cache / "sources";
    switch (options.source) {
    case Options::Source::noaa:
        return {download_noaa_cell(options.input, source_cache, options.refresh, options.offline)};
    case Options::Source::local:
        return {prepare_enc_source(options.input, source_cache)};
    case Options::Source::url:
        return {download_enc_url(options.input, source_cache, options.refresh, options.offline)};
    case Options::Source::chart1:
        break;
    }

    const auto files = options.chart1_archive.empty()
        ? download_enc_sources(chart1_url, source_cache, options.refresh, options.offline)
        : prepare_enc_sources(options.chart1_archive, source_cache);
    std::vector<fs::path> ordered;
    ordered.reserve(chart1_panels.size());
    for (const auto id : chart1_panels) {
        const auto matches = [id](const fs::path& file) { return canonical_panel(file.stem().string()) == id; };
        const auto panel = std::ranges::find_if(files, matches);
        if (panel == files.end()) {
            throw std::runtime_error("Chart 1 exchange set is missing cell " + std::string(id));
        }
        if (std::find_if(std::next(panel), files.end(), matches) != files.end()) {
            throw std::runtime_error("Chart 1 exchange set contains duplicate cell " + std::string(id));
        }
        ordered.push_back(*panel);
    }
    if (options.list_panels) {
        for (const auto id : chart1_panels) {
            std::cout << id << (id == overview_panel ? " (overview)" : "") << '\n';
        }
        return {};
    }
    if (options.panel.empty()) {
        return ordered;
    }
    const auto panel = std::ranges::find(chart1_panels, options.panel);
    if (panel == chart1_panels.end()) {
        throw std::invalid_argument("unknown Chart 1 panel " + options.panel + " (see --list-panels)");
    }
    return {std::move(ordered[static_cast<std::size_t>(panel - chart1_panels.begin())])};
}

int run(const Options& options) {
    if (options.help) {
        std::cout << usage;
        return 0;
    }
    if (options.prepare_catalogue) {
        const auto started = std::chrono::steady_clock::now();
        const auto built = prepare_portrayal_catalogue(options.cache / "portrayal", options.catalogue, options.offline);
        const auto elapsed = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
        std::cout << "Portrayal catalogue prepared in " << (options.cache / "portrayal").string() << " ("
                  << built << " atlas(es) built, " << elapsed << " s)\n";
        return 0;
    }
    if (options.pdf_layout == Options::PdfLayout::furniture_reference) {
        export_pdf_furniture_reference(options.pdf);
        std::cout << "Wrote vector PDF " << options.pdf.string() << '\n';
        return 0;
    }
    const auto started = std::chrono::steady_clock::now();
    const auto cells = select_cells(options);
    if (options.list_panels) {
        return 0;
    }
    const bool full_chart1 = cells.size() > 1;
    const auto id = full_chart1 ? "S-57 Chart 1" : cells.front().stem().string();
    const bool chart1 = full_chart1 || std::ranges::find(chart1_panels, canonical_panel(id)) != chart1_panels.end();
    auto settings = portrayal_settings(options.portrayal, chart1);
    const bool paper = options.pdf_layout == Options::PdfLayout::paper;
    settings.paper_isogonics = paper;
    settings.paper_annotations = paper;
    auto atlas = load_portrayal_atlas(options.cache / "portrayal", options.catalogue, options.offline, options.palette);
    std::cout << "Portrayal atlas cache " << (atlas.cache_hit ? "hit" : "miss") << " ("
              << atlas.symbols.size() << " entries, " << atlas.image.width << 'x' << atlas.image.height << ")\n";
    // S-101 charts were once drawn from S-57 names.
    const std::string render_version = std::string(CHART_SCENE_VERSION) + ':' + atlas.digest + portrayal_cache_suffix(settings) +
                                       (isS101Cell(cells.front()) ? ":native" : "");
    const auto key = scene_cache_key(cells, render_version);
    const auto cache_file = options.cache / "scenes" / (key + ".bin");
    auto cached = read_scene_cache(cache_file);
    RenderScene scene;
    if (cached) {
        std::cout << "Scene cache hit " << id << '\n';
        scene = std::move(*cached);
    } else {
        std::cout << "Scene cache miss " << id << '\n';
        auto patterns = read_chart1_patterns(atlas, settings);
        patterns.palette = atlas.colors;
        patterns.symbol_atlas = &atlas;
        auto enc = full_chart1 ? read_chart1(cells, &patterns, settings) : read_enc(cells.front(), nullptr, &patterns, settings);
        const auto stats = portray(enc, atlas, scene.symbols, settings, chart1);
        std::cout << "Mapped " << stats.mapped_points << " points and " << stats.sounding_labels << " soundings"
                  << " (" << stats.unsupported_points << " unsupported points, " << stats.rule_errors
                  << " rule errors, " << stats.missing_symbols << " missing symbols)\n";
        scene.bounds = enc.bounds;
        scene.origin = enc.origin;
        scene.triangles = std::move(enc.triangles);
        scene.lines = std::move(enc.lines);
        scene.features = std::move(enc.features);
        const bool isogonics = paper && std::ranges::any_of(scene.features, [](const auto& feature) {
            return feature.acronym == "MAGVAR" && feature.dimension == 1;
        });
        if (scene.triangles.empty() && scene.lines.empty() && scene.symbols.empty() && !isogonics) {
            throw std::runtime_error("the selected ENC contains no supported display features");
        }
        if (options.source == Options::Source::local && scene_cache_key(cells, render_version) != key) {
            throw std::runtime_error("the ENC changed during preprocessing; reopen it after the update finishes");
        }
        write_scene_cache(cache_file, scene);
    }
    scene.background = atlas.colors.color("NODTA");
    const auto duration = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - started);
    std::cout << id << " ready in " << duration.count() << " ms (" << cells.size()
              << (cells.size() == 1 ? " cell, " : " cells, ") << scene.triangles.size() / 3
              << " triangles, " << scene.lines.size() / 2 << " line segments, " << scene.symbols.size()
              << " symbol instances)\n" << std::flush;
    if (!options.feature_info.empty()) {
        write_feature_info(std::cout, scene.features, options.feature_info);
        return 0;
    }
    if (!options.pdf.empty()) {
        std::vector<ChartFurnitureData> furniture;
        std::vector<MarinaFacility> marinas;
        PdfTideTables tides;
        if (paper) {
            furniture.reserve(cells.size());
            for (const auto& cell : cells) {
                furniture.push_back(read_chart_furniture_data(cell));
                if (options.pdf_tables) {
                    auto facilities = read_marina_facilities(cell);
                    std::ranges::move(facilities, std::back_inserter(marinas));
                }
            }
            if (options.pdf_tables || !options.tide_stations.empty()) {
                const auto stream_cells = options.pdf_tables
                    ? std::span<const fs::path>(cells) : std::span<const fs::path>{};
                tides = read_pdf_tide_tables(stream_cells, options.tide_stations);
            }
            if (options.source == Options::Source::local && scene_cache_key(cells, render_version) != key) {
                throw std::runtime_error("the ENC changed during paper export; reopen it after the update finishes");
            }
        }
        const PdfPaperLayout layout{furniture, options.magnetic_point, &tides, marinas, options.pdf_tables};
        export_pdf(options.pdf, scene, atlas, id, options.pdf_scale, paper ? &layout : nullptr,
                   options.pdf_grid.value_or(true));
        std::cout << "Wrote vector PDF " << options.pdf.string() << '\n';
    }
    return 0;
}

} // namespace
} // namespace chart

namespace chart {
int pdfCommand(int argc, char** argv) {
    chart::platform::initializeRuntime();
    try {
        return chart::run(chart::parse_options(argc, argv));
    } catch (const std::exception& error) {
        std::cerr << "chart-pdf: " << error.what() << '\n';
        return 1;
    }
}
} // namespace chart
#include <chart_api/chart/engine.hpp>
#include <chart_api/chart/pdf.hpp>

chart_api::chart::Result<chart_api::chart::Operation> chart_api::chart::exportPdf(Engine& engine, PdfRequest request) {
    using Native = ::chart::Options;
    auto settings = engine.options().snapshot();
    if (request.output.empty() ||
        (request.scale && (!std::isfinite(*request.scale) || *request.scale <= 0)) ||
        (request.source != PdfSource::chart1 && (request.input.empty() || !request.chart1Archive.empty() || !request.panel.empty())) ||
        (request.layout != PdfLayout::paper && (request.magneticPoint || request.tables || !request.tideStations.empty())) ||
        (request.layout == PdfLayout::furnitureReference && (request.source != PdfSource::chart1 || request.scale || !request.panel.empty() || !request.chart1Archive.empty())))
        return Error{ErrorCode::invalidArgument,"Invalid PDF source, output, layout or scale"};
    Native options;
    if (auto point = request.magneticPoint) {
        if (!(std::abs(point->latitude)<=90 && std::abs(point->longitude)<=180))
            return Error{ErrorCode::invalidArgument,"Invalid magnetic point"};
        options.magnetic_point = ::chart::EncOrigin{point->longitude, point->latitude};
    }
    options.source = static_cast<Native::Source>(request.source);
    options.pdf_layout = static_cast<Native::PdfLayout>(request.layout);
    options.pdf = std::move(request.output);
    options.input = std::move(request.input);
    options.panel = ::chart::canonical_panel(request.panel);
    options.chart1_archive = std::move(request.chart1Archive);
    options.pdf_grid = request.grid;
    options.pdf_tables = request.tables;
    options.pdf_scale = request.scale.value_or(0);
    options.tide_stations = std::move(request.tideStations);
    options.cache = settings.storage.cacheDirectory;
    options.catalogue = settings.storage.catalogue;
    options.offline = settings.network.chartsOffline();
    options.refresh = settings.network.refresh;
    const auto& p=settings.portrayal;
    options.palette=static_cast<::chart::ChartPalette>(p.palette);
    options.portrayal={p.safetyDepth,p.safetyContour,p.shallowContour,p.deepContour,p.depthShades==DepthShades::two,
                       p.shallowPattern,p.contourLabels,p.simplifiedSymbols,p.plainBoundaries,p.dataQuality,p.shallowWaterDangers,{}};
    if (auto dates = p.dateRange)
        options.portrayal.date_range=::chart::PortrayalDateRange{dates->first,dates->last};
    return engine.submit([o=std::move(options)](std::stop_token token, const auto&) mutable -> Result<void> {
        if(token.stop_requested())return Error{ErrorCode::cancelled,"PDF cancelled"};
        try {
            if(o.cache.empty())o.cache=::chart::defaultCacheDirectory();
            ::chart::run(o);
            return {};
        } catch(const std::invalid_argument& e) {
            return Error{ErrorCode::invalidArgument,e.what()};
        } catch(const std::exception& e) {
            return Error{ErrorCode::storage,e.what()};
        }
    });
}
