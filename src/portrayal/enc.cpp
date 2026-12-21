/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "portrayal/native_enc/detail.hpp"

namespace chart {

EncScene read_enc(const std::filesystem::path& base_cell, EncCellLayout* layout,
                  const Chart1Patterns* patterns, const PortrayalSettings& settings, bool feature_info,
                  const ChartDataset* ingested, std::stop_token stop) {
    const auto standard = ingested ? ingested->metadata.standard :
        (isS101Cell(base_cell) ? EncStandard::s101 : EncStandard::s57);
    auto input = openChartDataset(base_cell, standard);
    std::optional<ChartDataset> local;
    if (!ingested) {
        local.emplace(readChartDataset(*input, base_cell, standard, stop));
        ingested = &*local;
    }
    const ChartRecordSource records{ingested->metadata, [&](const ChartRecordConsumer& visit) {
        for (const auto& feature : ingested->features) visit(feature);
    }};
    return readEncodedRecords(input.get(), layout, patterns, settings, feature_info, records, stop);
}

EncScene read_enc_streamed(const std::filesystem::path&, EncCellLayout* layout,
                           const Chart1Patterns* patterns, const PortrayalSettings& settings,
                           const ChartRecordSource& records, const std::filesystem::path& workspace,
                           const EncSceneConsumer& consumer, std::stop_token stop, AreaGeometryCache* areaGeometry) {
    if (!consumer.point || !consumer.sounding) throw std::invalid_argument("Incomplete ENC primitive consumer");
    return readEncodedRecords(nullptr, layout, patterns, settings, false, records, stop, &consumer, workspace, areaGeometry);
}

} // namespace chart
