/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "enc/basic_enc/detail.hpp"

namespace chart {

Chart compileEnc(const std::filesystem::path& baseCell, std::stop_token stop, const ChartDataset* ingested,
                 const PortrayalSettings& settings) {
    checkStop(stop);
    registerGdalDrivers();
    const char* const drivers[] = {"S57", nullptr};
    const char* const options[] = {
        "UPDATES=APPLY", "SPLIT_MULTIPOINT=ON", "ADD_SOUNDG_DEPTH=ON", "RECODE_BY_DSSI=ON", "LNAM_REFS=ON", nullptr,
    };
    std::unique_ptr<GDALDataset, decltype(&GDALClose)> dataset(
        static_cast<GDALDataset*>(GDALOpenEx(chart::platform::narrow(baseCell).c_str(), GDAL_OF_VECTOR | GDAL_OF_VERBOSE_ERROR,
                                            drivers, options, nullptr)), GDALClose);
    if (!dataset) {
        throw std::runtime_error("Cannot open S-57 base cell " + baseCell.string() + ": " + CPLGetLastErrorMsg());
    }
    Chart chart;
    chart.name = baseCell.stem().string();
    chart.usageBand = usageBand(chart.name, 0);
    bool inland = false;
    if (auto* metadata = dataset->GetLayerByName("DSID")) {
        const Feature feature(metadata->GetNextFeature(), OGRFeature::DestroyFeature);
        if (feature) {
            const double scale = number(*feature, "DSPM_CSCL").value_or(0);
            if (scale >= 1 && scale <= std::numeric_limits<std::uint32_t>::max()) {
                chart.compilationScale = static_cast<std::uint32_t>(scale);
            }
            inland = number(*feature, "DSID_PRSP").value_or(0) == 10;
            chart.usageBand = inland
                ? (chart.compilationScale ? chartBandForScale(chart.compilationScale) : 0U)
                : usageBand(chart.name, number(*feature, "DSID_INTU").value_or(0));
        }
    }
    auto safetyContour = std::numeric_limits<double>::infinity();
    if (auto* contours = dataset->GetLayerByName("DEPCNT")) {
        contours->ResetReading();
        for (Feature entry(contours->GetNextFeature(), OGRFeature::DestroyFeature); entry;
             entry.reset(contours->GetNextFeature())) {
            checkStop(stop);
            if (const auto value = number(*entry, "VALDCO"); value && *value >= settings.safety_contour &&
                entry->GetGeometryRef() && !entry->GetGeometryRef()->IsEmpty()) {
                safetyContour = std::min(safetyContour, *value);
                if (safetyContour == settings.safety_contour) break;
            }
        }
    }
    chart.safetyPortrayal = CellSafetyPortrayal{settings.safety_depth, settings.safety_contour,
        std::isfinite(safetyContour) ? std::optional{safetyContour} : std::nullopt};
    if (!std::isfinite(safetyContour)) safetyContour = settings.safety_contour;
    MeshBuilder builder(std::move(chart), referenceCoordinates(*dataset, stop), stop,
                        std::filesystem::temp_directory_path(), settings, safetyContour, inland);
    for (const auto name : aidAssociationSources) {
        auto* layer = dataset->GetLayerByName(name.data());
        if (!layer) continue;
        layer->ResetReading();
        for (Feature feature(layer->GetNextFeature(), OGRFeature::DestroyFeature); feature;
             feature.reset(layer->GetNextFeature())) {
            checkStop(stop);
            const auto owner = MeshBuilder::featureLongName(*feature);
            if (name.starts_with("BOY") || name.starts_with("BCN") || name == "TOPMAR") {
                builder.recordAidAnchor(name, feature->GetGeometryRef(), owner);
            }
            const auto referencesIndex = enc_codes::fieldIndex(*feature, "LNAM_REFS");
            const auto rolesIndex = enc_codes::fieldIndex(*feature, "FFPT_RIND");
            if (!owner || referencesIndex < 0 || rolesIndex < 0) continue;
            const auto* references = feature->GetFieldAsStringList(referencesIndex);
            int count{};
            const auto* roles = feature->GetFieldAsIntegerList(rolesIndex, &count);
            if (!roles || CSLCount(references) != count) continue;
            bool hasEquipment = false;
            for (int i = 0; i < count; ++i) {
                if (name == "TOPMAR" && roles[i] == 1) builder.linkAid(owner, featureIdentity(references[i]));
                if (name != "TOPMAR" && roles[i] == 2) {
                    builder.linkAid(featureIdentity(references[i]), owner);
                    hasEquipment = true;
                }
            }
            if (hasEquipment) builder.recordAidSupportBody(name, *feature, owner);
        }
    }
    for (const auto name : reliefAidSources) {
        auto* layer = dataset->GetLayerByName(name.data());
        if (!layer) continue;
        layer->ResetReading();
        for (Feature feature(layer->GetNextFeature(), OGRFeature::DestroyFeature); feature;
             feature.reset(layer->GetNextFeature())) {
            checkStop(stop);
            builder.recordReliefAid(name, *feature);
        }
    }
    std::map<std::pair<std::string_view, std::string_view>, std::uint32_t> sourceRecords;
    if (ingested) {
        if (ingested->features.size() > std::numeric_limits<std::uint32_t>::max()) {
            throw std::runtime_error("ENC dataset has too many records for portrayal");
        }
        for (std::size_t i = 0; i < ingested->features.size(); ++i) {
            const auto& entry = ingested->features[i];
            if (entry.kind != RecordKind::feature) continue;
            const auto [record, added] = sourceRecords.try_emplace(
                std::pair{std::string_view(entry.sourceType), std::string_view(entry.sourceId)},
                static_cast<std::uint32_t>(i + 1));
            if (!added) record->second = 0;
        }
    }
    for (int index = 0; index < dataset->GetLayerCount(); ++index) {
        auto* layer = dataset->GetLayer(index);
        if (!layer) {
            continue;
        }
        const std::string_view name = layer->GetName();
        if (!renderedLayer(name) && name != "M_COVR" && name != "SOUNDG") {
            continue;
        }
        layer->ResetReading();
        for (Feature feature(layer->GetNextFeature(), OGRFeature::DestroyFeature); feature;
             feature.reset(layer->GetNextFeature())) {
            checkStop(stop);
            const std::string_view longName = feature->GetFieldAsString("LNAM");
            const std::string localName = longName.empty() ? std::string(name) + ':' +
                (feature->IsFieldSetAndNotNull(feature->GetFieldIndex("RCID"))
                    ? feature->GetFieldAsString("RCID") : std::to_string(feature->GetFID())) : std::string{};
            const auto record = sourceRecords.find({name, longName.empty() ? std::string_view(localName) : longName});
            builder.read(name, *feature, record == sourceRecords.end() ? 0 : record->second,
                         MeshBuilder::featureLongName(*feature));
        }
    }
    return builder.finish();
}

Chart compileEnc(const std::filesystem::path& baseCell, const ChartRecordSource& records,
                 const TileSink& sink, const std::filesystem::path& workspace, std::stop_token stop,
                 const PortrayalSettings& settings) {
    checkStop(stop);
    auto safetyContour = std::numeric_limits<double>::infinity();
    std::optional<Point> fallback;
    std::optional<Point> coverage;
    records.replayKind(RecordKind::feature, [&](const ChartFeature& feature, std::size_t) {
        checkStop(stop);
        const auto name = std::string_view(feature.sourceType);
        if (name == "DEPCNT" && !feature.geometry.empty() && safetyContour > settings.safety_contour) {
            if (const auto* attribute = featureAttribute(feature.sourceAttributes, "VALDCO")) {
                auto contour = std::numeric_limits<double>::infinity();
                if (const auto* value = std::get_if<double>(attribute)) contour = *value;
                if (const auto* value = std::get_if<std::int64_t>(attribute)) contour = static_cast<double>(*value);
                if (contour >= settings.safety_contour) safetyContour = std::min(safetyContour, contour);
            }
        }
        if (!feature.bounds || coverage) return;
        if (name == "M_COVR") {
            const auto* category = featureAttribute(feature.sourceAttributes, "CATCOV");
            if (category && attributeText(*category) != "1") return;
        } else if (fallback || (!renderedLayer(name) && name != "SOUNDG")) {
            return;
        }
        const auto [minX, minY, maxX, maxY] = *feature.bounds;
        const double longitude = maxX - minX > 180 ? maxX : (minX + maxX) * 0.5;
        const double latitude = (minY + maxY) * 0.5;
        if (std::isfinite(longitude) && std::isfinite(latitude)) {
            (name == "M_COVR" ? coverage : fallback) = Point{longitude, latitude};
        }
    }, [&](std::string_view source, std::string_view) {
        return (!coverage && (!fallback || source == "M_COVR")) ||
               (source == "DEPCNT" && safetyContour > settings.safety_contour);
    });
    if (!coverage && !fallback) throw std::runtime_error("The S-57 cell contains no geographic geometry");

    Chart chart;
    chart.name = baseCell.stem().string();
    chart.compilationScale = records.metadata.compilationScale;
    const bool inland = isInlandEnc(records.metadata);
    chart.usageBand = inland
        ? (chart.compilationScale ? chartBandForScale(chart.compilationScale) : 0U)
        : usageBand(chart.name, records.metadata.usageBand);
    chart.safetyPortrayal = CellSafetyPortrayal{settings.safety_depth, settings.safety_contour,
        std::isfinite(safetyContour) ? std::optional{safetyContour} : std::nullopt};
    if (!std::isfinite(safetyContour)) safetyContour = settings.safety_contour;
    MeshBuilder builder(std::move(chart), coverage ? *coverage : *fallback, stop, workspace,
                        settings, safetyContour, inland, sink);
    records.replaySourceTypes(aidAssociationSources, ChartRecordLinks::required, [&](const ChartFeature& feature, std::size_t) {
        const auto owner = featureIdentity(feature.sourceId);
        const bool topmark = feature.sourceType == "TOPMAR";
        const bool hasEquipment = !topmark && std::ranges::any_of(feature.links, [](const FeatureLink& link) {
            return link.kind == RecordKind::feature && link.role == "2";
        });
        const bool body = feature.sourceType.starts_with("BOY") || feature.sourceType.starts_with("BCN");
        if ((topmark || hasEquipment || body) && feature.bounds &&
            feature.bounds->minX == feature.bounds->maxX && feature.bounds->minY == feature.bounds->maxY) {
            const auto point = makePortrayalRecord(feature);
            if (topmark || body) {
                builder.recordAidAnchor(feature.sourceType, point->GetGeometryRef(), owner);
            }
            if (hasEquipment) builder.recordAidSupportBody(feature.sourceType, *point, owner);
        }
        for (const auto& link : feature.links) {
            if (link.kind != RecordKind::feature) continue;
            if (topmark && link.role == "1") builder.linkAid(owner, featureIdentity(link.targetId));
            if (!topmark && link.role == "2") builder.linkAid(featureIdentity(link.targetId), owner);
        }
    }, stop);
    records.replaySourceTypes(reliefAidSources, ChartRecordLinks::optional, [&](const ChartFeature& feature, std::size_t) {
        if (!feature.bounds || feature.bounds->minX != feature.bounds->maxX ||
            feature.bounds->minY != feature.bounds->maxY) return;
        const auto point = makePortrayalRecord(feature);
        builder.recordReliefAid(feature.sourceType, *point);
    }, stop);
    records.replayKind(RecordKind::feature, [&](const ChartFeature& feature, std::size_t ordinal) {
        checkStop(stop);
        if (ordinal > std::numeric_limits<std::uint32_t>::max()) {
            throw std::runtime_error("ENC dataset has too many records for portrayal");
        }
        const auto name = std::string_view(feature.sourceType);
        if (feature.geometry.empty() || (!renderedLayer(name) && name != "M_COVR" && name != "SOUNDG")) return;
        const auto row = makePortrayalRecord(feature);
        builder.read(name, *row, static_cast<std::uint32_t>(ordinal), featureIdentity(feature.sourceId));
    });
    return builder.finish();
}

} // namespace chart
