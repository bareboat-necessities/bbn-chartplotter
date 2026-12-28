#pragma once
#include "map_types.hpp"
#include <array>
#include <string>
#include <string_view>
#include <vector>
#include <set>
#include <optional>
#include <span>

namespace chart {
// Interactive choices are keyed by loader identity, independent of resident
// pages, provider switches and the lifetime of the on-screen controls.
struct ChartQuilt {
    std::set<std::string, std::less<>> hidden;
    std::string reference;
    bool single{};
    // Charts drawn in place of a newer S-57 or S-101 chart of the same cell.
    std::set<std::string, std::less<>> editions{};
};

// Value snapshot at the chart center, including usable sheets obscured by
// another chart. Bounds and optional polygon are in the view's longitude copy.
struct ChartStackEntry {
    std::string id;
    std::uint32_t scale{};
    unsigned band{};
    Bounds bounds;
    std::vector<std::uint8_t> polygon{};
    std::string name{};
    bool available{true}; // Keep a failed manual choice until it recovers or leaves the center.
    std::string sharedCell{}; // Set when both an S-57 and an S-101 chart show the cell.
    bool s101{};
    bool replaced{}; // The other one is drawn.

    bool operator==(const ChartStackEntry&) const = default;
};

enum class ChartProvider { noaa, local, usace, elwis, euris, brasil, peru, openseamap, cm93 };

// Provider visibility is independent of the feature layers within each chart.
struct ChartProviderSelection {
    unsigned mask{~0U};

    [[nodiscard]] constexpr bool contains(ChartProvider provider) const {
        return (mask & (1U << static_cast<unsigned>(provider))) != 0;
    }
    constexpr void set(ChartProvider provider, bool enabled) {
        const auto bit = 1U << static_cast<unsigned>(provider);
        if (enabled) mask |= bit;
        else mask &= ~bit;
    }
    [[nodiscard]] bool includesCell(std::string_view id) const;
    bool operator==(const ChartProviderSelection&) const = default;
};

inline constexpr std::array activeChartProviders{ChartProvider::noaa, ChartProvider::usace,
    ChartProvider::elwis, ChartProvider::brasil, ChartProvider::peru, ChartProvider::openseamap, ChartProvider::cm93};
// CM93 joins them once cells were imported.
inline constexpr std::array automaticChartProviders{ChartProvider::usace, ChartProvider::elwis,
    ChartProvider::brasil, ChartProvider::peru, ChartProvider::openseamap};

[[nodiscard]] constexpr bool isInlandProvider(ChartProvider provider) {
    return provider == ChartProvider::usace || provider == ChartProvider::elwis;
}

[[nodiscard]] inline bool isCommunityChart(std::string_view id) {
    return id.starts_with("openseamap:");
}


[[nodiscard]] bool rasterIdentity(std::string_view cell);
}

namespace chart_api::chart::detail {
// The piano can also unhide without selecting. That gesture is resolved by the UI.
template <class Quilt, class Stack, class Entry>
void selectChart(Quilt& next, const Stack& entries, const Entry& entry, bool single, bool hide) {
    if (hide) {
        next.hidden.insert(entry.id);
        if (next.reference == entry.id) {
            next.reference.clear();
            next.single = false;
        }
        return;
    }
    next.hidden.erase(entry.id);
    next.reference = entry.id;
    next.single = single;
    if (entry.replaced) {
        for (auto& other : entries)
            if (other.sharedCell == entry.sharedCell)
                next.editions.erase(other.id);
        next.editions.insert(entry.id);
    }
}
} // namespace chart_api::chart::detail

namespace chart_api::chart {
using ::chart::ChartQuilt;
using ::chart::ChartStackEntry;
using ::chart::ChartProviderSelection;
using ::chart::ChartProvider;
// Immutable frame metadata for the chart piano, attributions and scale indicators.
struct PaintedChart {
 std::string id;
 unsigned nativeScale{};
 std::optional<std::string> rasterDepthUnits;
 bool soundings{}, community{}, communityDepth{}, basicSymbols{};
};
struct StackSummary {
 std::vector<PaintedChart> charts;
 std::vector<std::string> pending;
};
inline void selectChart(ChartQuilt& quilt, std::span<const ChartStackEntry> stack,const ChartStackEntry& entry, bool single, bool hide){
 detail::selectChart(quilt,stack,entry,single,hide);
}
}

namespace chart {
// Old commercial data that the user imported. It is never downloaded, and
// official charts of the same usage band go first.
[[nodiscard]] inline bool isLegacyChart(std::string_view id) {
    return id.starts_with("cm93:");
}

}
