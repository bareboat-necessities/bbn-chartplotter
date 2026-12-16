/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once
#include "charts/chart_inventory.hpp"
#include "third_party/osea/identity.hpp"

namespace chart {

inline constexpr std::string_view oseaProduct = osea::productName;

// The installed inventory owns visibility. Apply the same test to selection,
// activation, rollback and the attached feature-store snapshot. The alias r
// denotes the inventory revision. Other providers retain their own policies.
inline const std::string& currentProductSql() {
    static const std::string predicate = " AND (r.provider<>" +
        std::to_string(static_cast<int>(ChartProvider::openseamap)) +
        " OR r.standard='" + std::string(oseaProduct) + "')";
    return predicate;
}

} // namespace chart
