/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "legacy_cm93v2/cm93.hpp"

#include "legacy_cm93v2/conversion.hpp"
#include "legacy_cm93v2/grid.hpp"
#include "legacy_cm93v2/package.hpp"

#include <algorithm>
#include <iostream>

namespace chart {

std::string_view cm93ConversionVersion() { return cm93::conversionVersion; }

std::size_t cm93PreparationBytes(const std::filesystem::path& package) {
    // The contents twice while a package is taken apart, then the tables of a
    // cell, of which soundings and objects take more room than in the file.
    constexpr std::size_t overhead = 8U << 20, contents = 6;
    return overhead + contents * cm93::packageContentBytes(package);
}

DatasetMetadata readCm93Records(const std::filesystem::path& path, const ChartRecordConsumer& consume,
                                std::stop_token stop) {
    const FeatureVocabulary vocabulary;
    auto package = cm93::readPackage(path);
    const auto& scale = *cm93::cellScale(package.cell);
    cm93::Converter converter(package.cell, package.dictionary, consume, stop, package.applyOffsets);
    std::string issueDate;
    for (auto& part : package.parts) {
        const cm93::Cell cell(std::move(part.bytes), stop);
        issueDate = std::max(issueDate, cm93::describe(cell, package.dictionary).issueDate);
        converter.convert(part.name, cell);
    }
    const auto& result = converter.result();
    if (result.rejected || result.partAttributes) {
        std::clog << "CM93 " << package.cell << " | " << result.objects << " objects, " << result.rejected
                  << " without usable geometry or class, " << result.partAttributes << " with unreadable attributes\n";
    }
    if (!result.undrawn.empty()) {
        std::string classes;
        for (const auto& [name, count] : result.undrawn) {
            classes += (classes.empty() ? "" : ", ") + name + ' ' + std::to_string(count);
        }
        std::clog << "CM93 " << package.cell << " | stored but not drawn: " << classes << '\n';
    }

    DatasetMetadata metadata;
    // The records carry S-101 types and attributes. Their source spelling is S-57.
    metadata.standard = EncStandard::s57;
    metadata.cell = package.cell;
    metadata.producer = spelling(ChartProducer::cm93);
    metadata.horizontalCrs = "EPSG:4326";
    metadata.depthUnits = "m";
    metadata.elevationUnits = "m";
    metadata.compilationScale = scale.denominator;
    metadata.usageBand = scale.usageBand;
    metadata.sourceAttributes = {
        {"DSID_DSNM", package.cell},
        {"DSID_INTU", std::int64_t{scale.usageBand}},
        {"DSID_ISDT", issueDate},
        {"DSPM_CSCL", std::int64_t{scale.denominator}},
        {"CM93_SCALE", std::string(1, scale.letter)},
        {"CM93_OFFSETS", std::string(package.applyOffsets ? "applied" : "not applied")},
    };
    return metadata;
}

ChartRecordSource spoolCm93Dataset(const std::filesystem::path& package, const std::filesystem::path& workspace,
                                  std::stop_token stop, std::size_t recordBufferBytes) {
    return spoolChartRecords([&](const ChartRecordConsumer& consume) { return readCm93Records(package, consume, stop); },
                             workspace, stop, recordBufferBytes);
}

} // namespace chart
