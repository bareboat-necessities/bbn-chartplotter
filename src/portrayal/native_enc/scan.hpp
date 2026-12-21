#pragma once

#include "portrayal/enc.hpp"
#include <utility>

namespace chart::native_enc_detail {
std::pair<EncOrigin, std::optional<double>> scanEncRecords(const ChartRecordSource& source,
                                                          std::optional<EncOrigin> origin,
                                                          const PortrayalSettings& settings, std::stop_token stop);
}
