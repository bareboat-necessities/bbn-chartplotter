/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "core/shared_name.hpp"
#include "third_party/osea/identity.hpp"

#include <array>
#include <cstdint>
#include <optional>
#include <string_view>
#include <type_traits>
#include <variant>

namespace chart {

// In-memory domains only. SQLite and user-visible metadata keep exact text.
// The delivery service and the chart producer can be different organizations.
enum class ChartProducer : std::uint8_t {
    empty, noaa, usace, armyCorps, elwis, bsh, hamburg, unknown, brazil, peru,
    agency550, agency553, agency7984, cm93, count
};
enum class InventoryStandard : std::uint8_t { empty, s57, s101, bsbKap, marine, inland, bsb, cm93, count };
enum class HorizontalCrs : std::uint8_t { empty, epsg4326, count };
enum class MeasurementUnit : std::uint8_t { empty, metres, feet, fathoms, count };

inline constexpr std::array<std::string_view, static_cast<unsigned>(ChartProducer::count)> producerNames{
    "", "NOAA", "USACE", "U.S. Army Corps of Engineers",
    "Wasserstraßen- und Schifffahrtsverwaltung des Bundes",
    "Bundesamt für Seeschifffahrt und Hydrographie", "Hamburg Port Authority", "Unknown chart producer",
    "Diretoria de Hidrografia e Navegação (DHN) / Centro de Hidrografia da Marinha (CHM)",
    "Dirección de Hidrografía y Navegación (DIHIDRONAV)",
    "550", "553", "7984", "C-MAP (CM93 v2)"
};
inline constexpr auto& spellings(ChartProducer) { return producerNames; }
inline constexpr auto spellings(InventoryStandard) {
    return std::array<std::string_view, static_cast<unsigned>(InventoryStandard::count)>{
        "", "S-57", "S-101", "BSB/KAP", "marine-s57", "ienc-2.4", "bsb-kap", "cm93-v2"};
}
inline constexpr auto spellings(HorizontalCrs) {
    return std::array<std::string_view, static_cast<unsigned>(HorizontalCrs::count)>{"", "EPSG:4326"};
}
inline constexpr auto spellings(MeasurementUnit) {
    return std::array<std::string_view, static_cast<unsigned>(MeasurementUnit::count)>{"", "m", "ft", "fm"};
}

// OSEA owns both enum domains. Only the product binding depends on which
// reader this build installs. Do not convert provider IDs to BBN numbers.
inline constexpr auto spellings(osea::Producer) {
    return std::array<std::string_view, 2>{"", osea::producerName};
}
// The five-band catalog reuses Harbor IDs with different content. Bind
// installed revisions to this layout as well as the public OSEA version.
inline constexpr std::string_view oseaProduct = "osea-v6-shared";
inline constexpr auto spellings(osea::Product) {
    return std::array<std::string_view, 2>{"", oseaProduct};
}

template<class Id>
constexpr std::string_view spelling(Id id) {
    return spellings(id).at(static_cast<std::size_t>(id));
}

// Unknown values, including national producer codes, own their spelling even
// after a SQLite step, catalogue refresh or the end of a decoder's name scope.
template<class Id, class ProviderId = std::monostate>
class InventoryValue {
    template<class Code>
    bool assign(std::string_view text) {
        static constexpr auto names = spellings(Code{});
        for (std::size_t i = 0; i < names.size(); ++i) {
            if (names[i] == text) {
                value_ = static_cast<Code>(i);
                return true;
            }
        }
        return false;
    }
    static constexpr bool hasProvider = !std::is_same_v<ProviderId, std::monostate>;
public:
    InventoryValue() = default;
    InventoryValue(Id value) : value_(value) {}
    InventoryValue(ProviderId value) requires hasProvider : value_(value) {}
    InventoryValue& operator=(std::string_view text) {
        if (assign<Id>(text)) return *this;
        if constexpr (hasProvider)
            if (assign<ProviderId>(text)) return *this;
        value_ = SharedName(text);
        return *this;
    }
    [[nodiscard]] std::optional<Id> code() const {
        if (const auto* id = std::get_if<Id>(&value_)) return *id;
        return {};
    }
    [[nodiscard]] std::string_view text() const {
        if (const auto id = code()) return spelling(*id);
        if constexpr (hasProvider)
            if (const auto* id = std::get_if<ProviderId>(&value_)) return spelling(*id);
        return std::get<SharedName>(value_).text();
    }
    [[nodiscard]] bool empty() const { return text().empty(); }
    operator std::string_view() const { return text(); }
    bool operator==(std::string_view other) const { return text() == other; }
    bool operator==(Id id) const { return code() == id; }
    bool operator==(ProviderId value) const requires hasProvider {
        const auto* id = std::get_if<ProviderId>(&value_);
        return id && *id == value;
    }
    bool operator==(const InventoryValue&) const = default;
private:
    std::variant<Id, SharedName, ProviderId> value_;
};

using InventoryProducer = InventoryValue<ChartProducer, osea::Producer>;
using InventoryProduct = InventoryValue<InventoryStandard, osea::Product>;

} // namespace chart
