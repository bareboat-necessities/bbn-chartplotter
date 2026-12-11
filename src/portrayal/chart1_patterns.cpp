/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "portrayal/chart1_patterns.hpp"
#include "portrayal/portrayal.hpp"
#include "portrayal/portrayal_bundle.hpp"

#include <libxml/parser.h>
#include <libxml/tree.h>

#include <charconv>
#include <cmath>
#include <map>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string_view>

namespace chart {
namespace {

using Document = std::unique_ptr<xmlDoc, decltype(&xmlFreeDoc)>;

bool named(const xmlNode* element, std::string_view name) {
    return element && element->type == XML_ELEMENT_NODE &&
           name == reinterpret_cast<const char*>(element->name);
}

const xmlNode* child(const xmlNode* element, std::string_view name) {
    for (auto* node = element ? element->children : nullptr; node; node = node->next) {
        if (named(node, name)) {
            return node;
        }
    }
    return nullptr;
}

std::string consume(xmlChar* value) {
    const std::unique_ptr<xmlChar, xmlFreeFunc> holder(value, xmlFree);
    return holder ? reinterpret_cast<const char*>(holder.get()) : "";
}

std::string content(const xmlNode* element) {
    return element ? consume(xmlNodeGetContent(element)) : "";
}

std::string attribute(const xmlNode* element, const char* name) {
    return element ? consume(xmlGetProp(element, reinterpret_cast<const xmlChar*>(name))) : "";
}

double numeric(std::string_view value, double minimum = 0.0) {
    const auto index = value.find_first_not_of(" \r\n\t");
    if (index == std::string_view::npos) {
        return 0.0;
    }
    value = value.substr(index, value.find_last_not_of(" \r\n\t") - index + 1);
    double result{};
    const auto* end = value.data() + value.size();
    const auto parsed = std::from_chars(value.data(), end, result);
    if (parsed.ec != std::errc{} || parsed.ptr != end || !std::isfinite(result) ||
        result < minimum || result > 1000) {
        throw std::runtime_error("Invalid IHO Chart 1 portrayal dimension " + std::string(value));
    }
    return result;
}

Chart1Stroke read_stroke(const xmlNode* element) {
    Chart1Stroke stroke;
    stroke.interval = numeric(content(child(element, "intervalLength")));
    stroke.offset = numeric(attribute(element, "offset"), -1000);
    const auto* pen = child(element, "pen");
    stroke.color = content(child(pen, "color"));
    stroke.width = numeric(attribute(pen, "width"));
    for (auto* node = element->children; node; node = node->next) {
        if (named(node, "dash")) {
            const auto start = numeric(content(child(node, "start")));
            const auto length = numeric(content(child(node, "length")), -1000);
            // A negative length extends backward from start (e.g. FERYRT01).
            stroke.dashes.push_back({start + std::min(length, 0.0), std::abs(length)});
        } else if (named(node, "symbol")) {
            stroke.symbols.push_back({attribute(node, "reference"), numeric(content(child(node, "position")))});
        }
    }
    if (!stroke.symbols.empty() && stroke.interval <= 0.0) {
        throw std::runtime_error("IHO Chart 1 line glyph has no repeat interval");
    }
    return stroke;
}

struct ParsedPatterns {
    std::unordered_map<std::string, std::vector<Chart1Stroke>> lines;
    std::unordered_map<std::string, Chart1Fill> fills;
};

ParsedPatterns parse_patterns(const PreparedCatalogue& catalogue) {
    ParsedPatterns result;
    for (const auto& [asset, xml] : catalogue.patterns) {
        const auto name = std::filesystem::path(asset).stem().string();
        const Document document(xmlReadMemory(xml.data(), static_cast<int>(xml.size()), name.c_str(),
                                              nullptr, XML_PARSE_NONET), xmlFreeDoc);
        if (!document) {
            throw std::runtime_error("Cannot parse IHO Chart 1 portrayal definition " + name);
        }
        const auto* root = xmlDocGetRootElement(document.get());
        if (named(root, "lineStyle")) {
            result.lines.emplace(name, std::vector{read_stroke(root)});
        } else if (named(root, "compositeLineStyle")) {
            std::vector<Chart1Stroke> strokes;
            for (auto* node = root->children; node; node = node->next) {
                if (named(node, "lineStyle")) {
                    strokes.push_back(read_stroke(node));
                }
            }
            if (strokes.empty()) {
                throw std::runtime_error("Empty composite IHO Chart 1 line style " + name);
            }
            result.lines.emplace(name, std::move(strokes));
        } else if (named(root, "symbolFill")) {
            const auto* v1 = child(root, "v1");
            const auto* v2 = child(root, "v2");
            Chart1Fill fill{attribute(child(root, "symbol"), "reference"),
                            numeric(content(child(v1, "x"))),
                            numeric(content(child(v2, "y"))),
                            numeric(content(child(v2, "x")), -1000)};
            if (fill.glyph.empty() || fill.repeat_x <= 0 || fill.repeat_y <= 0 ||
                numeric(content(child(v1, "y"))) != 0) {
                throw std::runtime_error("Unsupported IHO Chart 1 fill layout " + name);
            }
            result.fills.emplace(name, std::move(fill));
        } else {
            throw std::runtime_error("Unexpected IHO Chart 1 portrayal definition " + name);
        }
    }
    return result;
}

// The definitions do not depend on the settings: parse them once per catalogue.
std::shared_ptr<const ParsedPatterns> parsed_patterns(const std::shared_ptr<const PreparedCatalogue>& catalogue) {
    static std::mutex mutex;
    static std::map<const PreparedCatalogue*, std::shared_ptr<const ParsedPatterns>> parsed;
    {
        const std::scoped_lock lock(mutex);
        if (const auto found = parsed.find(catalogue.get()); found != parsed.end()) {
            return found->second;
        }
    }
    auto patterns = std::make_shared<const ParsedPatterns>(parse_patterns(*catalogue));
    const std::scoped_lock lock(mutex);
    return parsed.emplace(catalogue.get(), std::move(patterns)).first->second;
}

} // namespace

std::optional<Chart1Fill> read_chart1_fill(const PortrayalAtlas& atlas, const std::string& name) {
    const auto parsed = parsed_patterns(atlas.prepared ? atlas.prepared : prepared_catalogue(atlas.catalogue));
    const auto found = parsed->fills.find(name);
    return found == parsed->fills.end() ? std::nullopt : std::optional{found->second};
}

Chart1Patterns read_chart1_patterns(std::shared_ptr<const PreparedCatalogue> catalogue,
                                    const PortrayalSettings& settings) {
    const auto parsed = parsed_patterns(catalogue);
    Chart1Patterns result;
    result.lines = parsed->lines;
    result.fills = parsed->fills;
    result.geometry_portrayal = std::make_shared<S101GeometryPortrayal>(std::move(catalogue), settings);
    return result;
}

Chart1Patterns read_chart1_patterns(const std::filesystem::path& catalogue, const PortrayalSettings& settings) {
    return read_chart1_patterns(prepared_catalogue(catalogue), settings);
}

Chart1Patterns read_chart1_patterns(const PortrayalAtlas& atlas, const PortrayalSettings& settings) {
    return read_chart1_patterns(atlas.prepared ? atlas.prepared : prepared_catalogue(atlas.catalogue), settings);
}

} // namespace chart
