/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "platform/files.hpp"
#include "enc/feature_model_gdal.hpp"
#include "enc/osea.hpp"
#include "enc/feature_model_codec.hpp"
#include "enc/s101_reader.hpp"
#include "enc/s101_text.hpp"
#include "enc/s101_vocabulary.hpp"
#include "enc/s57_vocabulary.hpp"
#include "enc/s57_slices.hpp"
#include "portrayal/scene.hpp"
#include "cache/cache_file.hpp"
#include "util/gdal_registration.hpp"

#include <zstd.h>
#include <cpl_conv.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstring>
#include <fstream>
#include <limits>
#include <ranges>
#include <stdexcept>
#include <type_traits>

namespace chart {
namespace {

constexpr double emptyNumber = 2'147'483'641.0;

int unsignedField(std::string_view value) {
    int result{};
    const auto parsed = std::from_chars(value.data(), value.data() + value.size(), result);
    return parsed.ec == std::errc{} && parsed.ptr == value.data() + value.size() && result >= 0 ? result : 0;
}

double scalar(const AttributeValue* value) {
    if (value) {
        if (const auto* integer = std::get_if<std::int64_t>(value)) return *integer;
        if (const auto* real = std::get_if<double>(value)) return *real;
        if (const auto* integers = std::get_if<std::vector<std::int64_t>>(value); integers && !integers->empty()) {
            return static_cast<double>(integers->front());
        }
        if (const auto* string = std::get_if<std::string>(value)) return unsignedField(*string);
    }
    return 0;
}

std::string valueText(const std::vector<FeatureAttribute>& attributes, std::string_view name) {
    if (const auto* value = featureAttribute(attributes, name)) return attributeText(*value);
    return {};
}

std::vector<FeatureAttribute> fieldsOf(const OGRFeature& row, EncStandard standard) {
    std::vector<FeatureAttribute> fields;
    const int countFields = row.GetFieldCount();
    std::size_t populated = 0;
    for (int i = 0; i < countFields; ++i) populated += row.IsFieldSet(i) || row.IsFieldNull(i);
    fields.reserve(populated);
    for (int index = 0; index < countFields; ++index) {
        if (!row.IsFieldSet(index) && !row.IsFieldNull(index)) continue;
        const auto* field = row.GetFieldDefnRef(index);
        AttributeValue value;
        if (row.IsFieldSetAndNotNull(index)) {
            int count{};
            switch (field->GetType()) {
            case OFTInteger:
            case OFTInteger64:
                if (field->GetSubType() == OFSTBoolean) {
                    value = row.GetFieldAsInteger(index) != 0;
                } else if (standard != EncStandard::s57 || row.GetFieldAsDouble(index) != emptyNumber) {
                    value = static_cast<std::int64_t>(row.GetFieldAsInteger64(index));
                }
                break;
            case OFTReal:
                if (const auto real = row.GetFieldAsDouble(index); std::isfinite(real) &&
                    (standard != EncStandard::s57 || real != emptyNumber)) {
                    value = real;
                }
                break;
            case OFTIntegerList: {
                const auto* items = row.GetFieldAsIntegerList(index, &count);
                value = items && count ? std::vector<std::int64_t>(items, items + count)
                                       : std::vector<std::int64_t>{};
                break;
            }
            case OFTInteger64List: {
                const auto* items = row.GetFieldAsInteger64List(index, &count);
                value = items && count ? std::vector<std::int64_t>(items, items + count)
                                       : std::vector<std::int64_t>{};
                break;
            }
            case OFTRealList: {
                const auto* items = row.GetFieldAsDoubleList(index, &count);
                value = items && count ? std::vector<double>(items, items + count) : std::vector<double>{};
                break;
            }
            case OFTStringList: {
                std::vector<std::string> items;
                auto values = row.GetFieldAsStringList(index);
                for (; values && *values; ++values) items.emplace_back(*values);
                value = std::move(items);
                break;
            }
            default:
                value = std::string(row.GetFieldAsString(index));
                break;
            }
        }
        fields.push_back({field->GetNameRef(), std::move(value)});
    }
    return fields;
}

// IEHG Inland ENC Feature Catalogue 2.4 (corrigendum 2). Numeric object
// codes also identify these records when the GDAL dictionary calls them Generic.
struct InlandObject {
    unsigned code;
    std::string_view type;
    std::string_view portrayalFallback{};
};

constexpr InlandObject inlandObjects[]{
    {17003, "DepthArea", "DEPARE"},
    {17004, "DistanceMark", "DISMAR"},
    {17005, "RestrictedArea"},
    {17010, "Berth"},
    {17011, "Bridge", "BRIDGE"},
    {17012, "CableOverhead", "CBLOHD"},
    {17016, "LockBasin", "LOKBSN"},
    {17018, "NavigationalSystemOfMarks"},
    {17021, "Pontoon", "PONTON"},
    {17022, "SoundingDatum"},
    {17023, "VerticalDatum"},
    {17024, "PipelineOverhead"},
    {17028, "LateralBeacon"},
    {17029, "LateralBuoy"},
    {17030, "Crane"},
    {17031, "Gate"},
    {17032, "ShorelineConstruction"},
    {17050, "NoticeMark", "NOTMRK"},
    {17051, "WaterwayAxis", "WTWAXS"},
    {17052, "WaterwayProfile", "WTWPRF"},
    {17056, "HarbourBasin", "HRBBSN"},
    {17058, "LockBasinPart"},
    {17066, "WaterwayArea"},
    {17067, "WaterwayGauge"},
    {18001, "MaximumPermittedShipDimensions"},
    {18002, "MaximumPermittedVesselSpeed"},
};

const InlandObject* inlandObject(const ChartFeature& feature) {
    const auto code = scalar(featureAttribute(feature.sourceAttributes, "OBJL"));
    const auto match = std::ranges::find(inlandObjects, code, &InlandObject::code);
    return match == std::end(inlandObjects) ? nullptr : &*match;
}

constexpr s57::FieldAlias inlandAliases[]{
    {"verdat", "verticalDatum"},
    {"restrn", "inlandRestrictionCode"},
    {"wtwdis", "waterwayDistance"},
    {"horcll", "horizontalClearanceLength"},
    {"horclw", "horizontalClearanceWidth"},
    {"refgag", "referenceWaterwayGauge"},
    {"hunits", "waterwayDistanceUnits"},
};

bool portrayAsString(std::string_view field) {
    constexpr std::string_view linkage[]{"NAME_RCNM", "NAME_RCID", "ORNT", "USAG", "MASK", "FFPT_RIND"};
    return std::ranges::find(linkage, field) == std::end(linkage);
}

FeatureAttribute normalizeS57Codes(FeatureAttribute& source, FeatureName target, bool soundingTechnique) {
    const auto* text = std::get_if<std::string>(&source.value());
    if (!text) return source.alias(std::move(target));
    std::vector<std::int64_t> codes;
    std::string_view remaining(*text);
    if (remaining.empty()) return {std::move(target), std::move(codes)};
    for (;;) {
        const auto separator = remaining.find(',');
        const auto token = remaining.substr(0, separator);
        std::int64_t code{};
        const auto parsed = std::from_chars(token.data(), token.data() + token.size(), code);
        if (parsed.ec != std::errc{} || parsed.ptr != token.data() + token.size() ||
            code < 0 || code > std::numeric_limits<int>::max()) {
            // Seabed lists can contain layer separators and positional blanks.
            return source.alias(std::move(target));
        }
        codes.push_back(soundingTechnique ? s101VerticalTechnique(static_cast<int>(code)) : code);
        if (separator == std::string_view::npos) return {std::move(target), std::move(codes)};
        remaining.remove_prefix(separator + 1);
    }
}

void normalizeS57(ChartFeature& feature, bool inland, bool inland24) {
    EncPoint conversion{0, 0, feature.sourceType, {}};
    const auto primitive = static_cast<int>(scalar(featureAttribute(feature.sourceAttributes, "PRIM")));
    for (auto& field : feature.sourceAttributes) {
        const auto* mapped = s57Attribute(field.code);
        const auto alias = std::ranges::find(s57::aliases, std::string_view(field.code), &s57::FieldAlias::first);
        if (mapped || alias != std::end(s57::aliases)) {
            FeatureName target(mapped ? std::string_view(mapped->target) : alias->second);
            if (mapped && mapped->kind == ValueKind::radar_conspicuous) {
                const auto code = scalar(&field.value());
                feature.attributes.emplace_back(std::move(target), code >= 1 && code <= 3
                    ? AttributeValue(code != 2) : AttributeValue(std::monostate{}));
            } else if (mapped && mapped->kind == ValueKind::list) {
                feature.attributes.push_back(normalizeS57Codes(field, std::move(target), field.code == "TECSOU"));
            } else {
                feature.attributes.push_back(field.alias(std::move(target)));
            }
        }
        // Only the finer feature-type decisions require these source fields.
        constexpr std::string_view branching[]{
            "BOYSHP", "CATSPM", "COLOUR", "COLPAT", "CATSCF", "CATMOR", "CATLIT", "SECTR1", "SECTR2",
            "CATLMK", "CATOBS", "INFORM", "CATWED", "CATCTR", "CATRUN", "CATREA",
        };
        if (std::ranges::find(branching, std::string_view(field.code)) != std::end(branching)) {
            conversion.attributes.emplace_back(field.code, attributeText(field.value()));
        }
    }
    if (const auto type = s57FeatureType(conversion, primitive)) {
        feature.type = type;
        feature.conversion = Conversion::Status::crosswalk;
    } else {
        feature.conversion = Conversion::Status::unmapped;
    }
    if (!inland) return;
    if (inland24) {
        for (auto& field : feature.sourceAttributes) {
            const auto alias = std::ranges::find(inlandAliases, std::string_view(field.code), &s57::FieldAlias::first);
            if (alias == std::end(inlandAliases) || featureAttribute(feature.attributes, alias->second)) continue;
            if (field.code == "restrn") {
                feature.attributes.push_back(normalizeS57Codes(field, alias->second, false));
            } else {
                feature.attributes.push_back(field.alias(alias->second));
            }
        }
        if (const auto* object = inlandObject(feature)) {
            feature.type = object->type;
            feature.conversion = object->portrayalFallback.empty()
                ? Conversion::Status::inlandId
                : Conversion::Status::inlandMapped;
        }
    }
    const auto* objectCode = featureAttribute(feature.sourceAttributes, "OBJL");
    const auto code = scalar(objectCode);
    if (feature.type.empty() && (feature.sourceType == "Generic" || (code >= 17000 && code < 19000))) {
        if (objectCode) feature.type = "InlandEncObject:" + attributeText(*objectCode);
        feature.conversion = Conversion::Status::inlandLimited;
    }
}

void s57Links(ChartFeature& feature) {
    const auto* refs = featureAttribute(feature.sourceAttributes, "LNAM_REFS");
    const auto* roles = featureAttribute(feature.sourceAttributes, "FFPT_RIND");
    const auto* names = refs ? std::get_if<std::vector<std::string>>(refs) : nullptr;
    const auto* roleList = roles ? std::get_if<std::vector<std::int64_t>>(roles) : nullptr;
    if (names) {
        for (std::size_t i{}; i < names->size(); ++i) {
            feature.links.push_back({RecordKind::feature, {}, (*names)[i], {},
                                     roleList && i < roleList->size() ? std::to_string((*roleList)[i]) : ""});
        }
    }
    const auto ints = [&](std::string_view key) -> const std::vector<std::int64_t>* {
        const auto* value = featureAttribute(feature.sourceAttributes, key);
        return value ? std::get_if<std::vector<std::int64_t>>(value) : nullptr;
    };
    const auto* ids = ints("NAME_RCID");
    const auto* recordNames = ints("NAME_RCNM");
    const auto* orientation = ints("ORNT");
    if (ids && recordNames) {
        for (std::size_t i{}; i < std::min(ids->size(), recordNames->size()); ++i) {
            std::string layer;
            switch ((*recordNames)[i]) {
            case 110: layer = "IsolatedNode"; break;
            case 120: layer = "ConnectedNode"; break;
            case 130: layer = "Edge"; break;
            case 140: layer = "Face"; break;
            default: layer = std::to_string((*recordNames)[i]); break;
            }
            feature.links.push_back({RecordKind::spatial, layer, layer + ':' + std::to_string((*ids)[i]), {},
                                     orientation && i < orientation->size() ? std::to_string((*orientation)[i]) : ""});
        }
    }
    if (feature.kind == RecordKind::spatial) {
        for (const auto* suffix : {"_0", "_1"}) {
            const auto id = valueText(feature.sourceAttributes, std::string("NAME_RCID") + suffix);
            const auto kind = valueText(feature.sourceAttributes, std::string("NAME_RCNM") + suffix);
            if (kind == "120" && !id.empty()) {
                feature.links.push_back({RecordKind::spatial, "ConnectedNode", "ConnectedNode:" + id, {},
                                         valueText(feature.sourceAttributes, std::string("TOPI") + suffix)});
            }
        }
    }
}

void s101Links(ChartFeature& feature) {
    // GDAL numbers repeated associations, for example featureAssociationRefRecordId[2].
    struct Association { std::string_view record, layer, code, role; RecordKind kind; };
    constexpr Association associations[]{
        {"infoAssociationRecordId", {}, "infoAssociationCode", "infoAssociationRoleCode", RecordKind::information},
        {"featureAssociationRefRecordId", "featureAssociationRefLayerName", "featureAssociationCode",
         "featureAssociationRoleCode", RecordKind::feature},
    };
    for (const auto& field : feature.sourceAttributes) {
        for (const auto& association : associations) {
            if (!field.code.starts_with(association.record)) continue;
            const auto text = [&](std::string_view name) {
                return valueText(feature.sourceAttributes, std::string(name).append(field.code.substr(association.record.size())));
            };
            feature.links.push_back({association.kind, association.layer.empty() ? std::string{} : text(association.layer),
                attributeText(field.value()), text(association.code), text(association.role)});
        }
    }
    // One value is a scalar and several are a list.
    const auto values = [&](std::string_view name) {
        std::vector<std::string> result;
        const auto* value = featureAttribute(feature.sourceAttributes, name);
        if (!value) return result;
        if (const auto* list = std::get_if<std::vector<std::string>>(value)) return *list;
        if (const auto* ids = std::get_if<std::vector<std::int64_t>>(value)) {
            for (const auto id : *ids) result.push_back(std::to_string(id));
        } else {
            result.push_back(attributeText(*value));
        }
        return result;
    };
    const auto spatial = [&](std::string_view prefix, std::string_view qualifier, const char* association) {
        const auto ids = values(std::string(prefix) + "RecordId");
        if (ids.empty()) return;
        const auto layers = values(std::string(prefix) + "LayerName");
        const auto roles = values(qualifier);
        for (std::size_t i{}; i < ids.size(); ++i) {
            const auto layer = i < layers.size() ? layers[i] : std::string{};
            feature.links.push_back({RecordKind::spatial, layer, layer + ':' + ids[i], association,
                                     i < roles.size() ? roles[i] : std::string{}});
        }
    };
    spatial("geometry", "geometryOrientation", "");
    spatial("mask", "maskIndicator", s101MaskAssociation.data());
}

// S-100 replaces the unknown parts of a date by hyphens: "----0630" and "2025----".
// GDAL reads a full date as "2025/06/30" and a single year as a number. Use the
// S-57 spelling for all of them: "20250630", "--0630" and "2025".
std::string compactDate(std::string text) {
    std::erase(text, '/');
    if (text.starts_with("----")) text.erase(0, 2);
    while (text.size() > 4 && text.ends_with("--")) text.resize(text.size() - 2);
    return text;
}

// Bring the values of an S-101 record into the form of the feature catalogue.
// GDAL numbers repeated values, as in colour[1] and colour[2]. Keep those of an
// integer attribute together, as S-57 lists do.
void normalizeS101(std::vector<FeatureAttribute>& attributes) {
    std::vector<std::pair<std::size_t, std::vector<std::int64_t>>> lists;
    std::size_t kept{};
    for (auto& field : attributes) {
        const std::string_view code = field.code;
        const auto open = code.ends_with(']') ? code.rfind('[') : code.npos;
        const auto path = code.substr(0, open);
        const auto dot = path.rfind('.');
        const auto* definition = catalogueAttribute(dot == path.npos ? path : path.substr(dot + 1));
        const auto* number = std::get_if<std::int64_t>(&field.value());
        if (definition && definition->type == AttributeType::date && !std::holds_alternative<std::monostate>(field.value())) {
            field = {field.code, compactDate(attributeText(field.value()))};
        } else if (definition && definition->type == AttributeType::integer && number && open != code.npos) {
            const auto list = std::ranges::find_if(lists, [&](const auto& entry) {
                return std::string_view(attributes[entry.first].code) == path;
            });
            if (list != lists.end()) {
                list->second.push_back(*number);
                continue;
            }
            lists.emplace_back(kept, std::vector{*number});
            field.code = FeatureName(std::string(path));
        }
        if (&field != &attributes[kept]) attributes[kept] = std::move(field);
        ++kept;
    }
    attributes.resize(kept);
    for (auto& [index, values] : lists) attributes[index] = {attributes[index].code, std::move(values)};
}

bool s57Spatial(std::string_view layer) {
    return layer == "IsolatedNode" || layer == "ConnectedNode" || layer == "Edge" || layer == "Face";
}

RecordKind recordKind(std::string_view layer, EncStandard standard) {
    if (standard == EncStandard::s57) {
        return s57Spatial(layer) ? RecordKind::spatial : RecordKind::feature;
    }
    if (layer == "informationType") return RecordKind::information;
    if (layer == "Point2D" || layer == "MultiPoint2D" || layer == "Curve" || layer == "CompositeCurve" ||
        layer == "Surface" || layer.starts_with("Point3D_") || layer.starts_with("MultiPoint3D_")) {
        return RecordKind::spatial;
    }
    return RecordKind::feature;
}

void readGeometry(ChartFeature& feature, const OGRGeometry& geometry) {
    OGREnvelope envelope;
    geometry.getEnvelope(&envelope);
    if (!std::isfinite(envelope.MinX) || !std::isfinite(envelope.MinY) ||
        !std::isfinite(envelope.MaxX) || !std::isfinite(envelope.MaxY)) return;
    feature.bounds = FeatureBounds{envelope.MinX, envelope.MinY, envelope.MaxX, envelope.MaxY};
    feature.geometry.resize(geometry.WkbSize());
    if (geometry.exportToWkb(wkbNDR, feature.geometry.data(), wkbVariantIso) != OGRERR_NONE) {
        throw std::runtime_error("Cannot serialize chart feature " + feature.sourceId);
    }
}

DatasetMetadata readMetadata(GDALDataset& dataset, const std::filesystem::path& path, EncStandard standard) {
    DatasetMetadata metadata;
    metadata.standard = standard;
    metadata.cell = path.stem().string();
    metadata.horizontalCrs = "EPSG:4326";
    if (standard == EncStandard::s57) {
        if (auto* layer = dataset.GetLayerByName("DSID")) {
            layer->ResetReading();
            const PortrayalRecord row(layer->GetNextFeature(), OGRFeature::DestroyFeature);
            if (row) metadata.sourceAttributes = fieldsOf(*row, standard);
            layer->ResetReading();
        }
        const auto field = [&](std::string_view key) { return valueText(metadata.sourceAttributes, key); };
        metadata.edition = field("DSID_EDTN");
        metadata.update = field("DSID_UPDN");
        metadata.producer = field("DSID_AGEN");
        metadata.compilationScale = unsignedField(field("DSPM_CSCL"));
        metadata.usageBand = unsignedField(field("DSID_INTU"));
        metadata.depthDatum = field("DSPM_SDAT");
        metadata.elevationDatum = field("DSPM_VDAT");
        const auto depthUnits = field("DSPM_DUNI");
        const auto heightUnits = field("DSPM_HUNI");
        // ENC requires metres. Preserve raw non-conforming values in DSPM
        // and decode feet only where the source code denotes scalar feet.
        metadata.depthUnits = depthUnits == "1" ? "m" : depthUnits == "3" ? "ft" : "";
        metadata.elevationUnits = heightUnits == "1" ? "m" : heightUnits == "2" ? "ft" : "";
    } else {
        for (auto fields = dataset.GetMetadata(); fields && *fields; ++fields) {
            const std::string_view entry(*fields);
            const auto equal = entry.find('=');
            if (equal != std::string_view::npos) {
                metadata.sourceAttributes.push_back({std::string(entry.substr(0, equal)),
                                                     std::string(entry.substr(equal + 1))});
            }
        }
        // The edition carries its update number, for example 4.2. Zero cancels the chart.
        metadata.edition = valueText(metadata.sourceAttributes, "DATASET_EDITION");
        if (const auto point = metadata.edition.find('.'); point != std::string::npos) {
            metadata.update = metadata.edition.substr(point + 1);
            metadata.edition.resize(point);
        }
        const auto identifier = valueText(metadata.sourceAttributes, "DATASET_IDENTIFIER");
        if (!identifier.empty()) metadata.cell = std::filesystem::path(identifier).stem().string();
        if (metadata.cell.size() >= 7 && metadata.cell.starts_with("101")) metadata.producer = metadata.cell.substr(3, 4);
        metadata.depthUnits = "m";
        metadata.elevationUnits = "m";
    }
    return metadata;
}

template<class Consume>
void readLayer(DatasetMetadata& metadata, OGRLayer& layer, std::stop_token stop, const Consume& consume) {
    const auto standard = metadata.standard;
    const std::string_view name = layer.GetName();
    if (name == "DSID") return;
    const auto kind = recordKind(name, standard);
    const bool inland = isInlandEnc(metadata);
    const bool inland24 = inland && inlandEncProfileVersion(metadata) == "2.4";
    const bool testEdition = isS101TestEdition(metadata);
    layer.ResetReading();
    for (PortrayalRecord row(layer.GetNextFeature(), OGRFeature::DestroyFeature); row;
         row.reset(layer.GetNextFeature())) {
        if (stop.stop_requested()) throw std::runtime_error("ENC ingestion canceled");
        ChartFeature feature;
        feature.kind = kind;
        feature.sourceType = name;
        feature.sourceAttributes = fieldsOf(*row, standard);
        if (standard == EncStandard::s57) {
            if (kind == RecordKind::feature) {
                feature.sourceId = valueText(feature.sourceAttributes, "LNAM");
                normalizeS57(feature, inland, inland24);
            }
            if (feature.sourceId.empty()) {
                auto id = valueText(feature.sourceAttributes, "RCID");
                if (id.empty()) id = std::to_string(row->GetFID());
                feature.sourceId = std::string(name) + ':' + id;
            }
            s57Links(feature);
        } else {
            if (kind == RecordKind::information) feature.type = valueText(feature.sourceAttributes, "informationType");
            if (kind == RecordKind::feature) feature.type = name.substr(0, name.find('_'));
            const auto id = valueText(feature.sourceAttributes, "recordId");
            feature.sourceId = id.empty() ? std::to_string(row->GetFID()) : id;
            if (kind == RecordKind::spatial) feature.sourceId = std::string(name) + ':' + feature.sourceId;
            // GDAL already exposes feature-catalogue attribute names and numeric types.
            // S-101 has no scale maximum: the field holds a filler value of the geometry link.
            constexpr std::string_view structural[]{
                "recordId", "recordVersion", "featureIdentificationNumber", "featureIdentificationSubdivision",
                "producingAgency", "geometryLayerName", "geometryRecordId", "geometryOrientation", "informationType",
                "maskLayerName", "maskRecordId", "maskIndicator", "scaleMaximum",
            };
            for (auto& field : feature.sourceAttributes) {
                if (std::ranges::find(structural, std::string_view(field.code)) == std::end(structural) &&
                    !field.code.starts_with("infoAssociation") && !field.code.starts_with("featureAssociation")) {
                    feature.attributes.push_back(field.alias(field.code));
                }
            }
            s101Links(feature);
            if (testEdition) renameS101TestEdition(feature);
            normalizeS101(feature.attributes);
            if (feature.type == "DataCoverage") {
                auto scale = scalar(featureAttribute(feature.attributes, "optimumDisplayScale"));
                if (scale <= 0) scale = scalar(featureAttribute(feature.attributes, "maximumDisplayScale"));
                if (std::isfinite(scale) && scale > 0 && scale <= std::numeric_limits<unsigned>::max()) {
                    const auto candidate = static_cast<unsigned>(scale);
                    auto& previous = metadata.compilationScale;
                    previous = previous ? std::min(previous, candidate) : candidate;
                }
            }
        }
        feature.scaleMinimum = scalar(featureAttribute(feature.attributes, "scaleMinimum"));
        feature.scaleMaximum = scalar(featureAttribute(feature.attributes, "scaleMaximum"));
        if (const auto* geometry = row->GetGeometryRef(); geometry && !geometry->IsEmpty()) {
            readGeometry(feature, *geometry);
            if (standard == EncStandard::s101 && geometry->Is3D()) {
                if (const auto* crs = geometry->getSpatialReference(); crs && crs->IsCompound()) {
                    const auto layerName = valueText(feature.sourceAttributes, "geometryLayerName");
                    const auto base = layerName.find('_');
                    const char* compoundName = crs->GetName();
                    const auto nameOfDatum = base == std::string_view::npos
                        ? std::string_view(compoundName ? compoundName : "") : std::string_view(layerName).substr(base + 1);
                    // Soundings may have different vertical datums in one dataset.
                    if (!nameOfDatum.empty()) {
                        feature.attributes.push_back({"sourceVerticalCrs", std::string(nameOfDatum)});
                    }
                }
            }
        }
        consume(std::move(feature));
    }
    layer.ResetReading();
}

template<class Consume>
DatasetMetadata readDatasetRecords(GDALDataset& input, const std::filesystem::path& path, EncStandard standard,
                                   std::stop_token stop, const Consume& consume) {
    FeatureVocabulary vocabulary;
    struct UniformDatum {
        std::string value;
        bool mixed{};
        void observe(const ChartFeature& record) {
            if (mixed) return;
            auto datum = valueText(record.attributes, "verticalDatum");
            if (datum.empty()) return;
            if (value.empty()) value = std::move(datum);
            else if (value != datum) {
                mixed = true;
                value.clear();
            }
        }
    };
    UniformDatum sounding;
    UniformDatum elevation;
    auto metadata = readMetadata(input, path, standard);
    // Opening the dataset already reported every edition difference.
    std::optional<S101ReaderMessages> messages;
    if (standard == EncStandard::s101) messages.emplace();
    for (int index{}; index < input.GetLayerCount(); ++index) {
        if (stop.stop_requested()) throw std::runtime_error("ENC ingestion canceled");
        if (auto* layer = input.GetLayer(index)) {
            readLayer(metadata, *layer, stop, [&](ChartFeature record) {
                if (standard == EncStandard::s101) {
                    if (record.type == "SoundingDatum") sounding.observe(record);
                    if (record.type == "VerticalDatumOfData") elevation.observe(record);
                }
                consume(std::move(record));
            });
        }
    }
    if (standard == EncStandard::s101) {
        if (!messages->damage().empty()) {
            throw std::runtime_error("Cannot read S-101 chart " + path.string() + " (" + messages->damage() + ')');
        }
        metadata.depthDatum = std::move(sounding.value);
        metadata.elevationDatum = std::move(elevation.value);
    }
    return metadata;
}

// Private to one preparation. Keep the WKB out of the reusable attribute
// buffer so a large surface neither doubles peak storage nor pins that
// capacity while subsequent small features are being replayed.
class NormalizedSpool {
    struct Lengths {
        std::uint32_t fields, geometry;
    };
    // Only overflow reaches this stream. Block boundaries are independent
    // of record boundaries, so one huge polygon still uses bounded scratch.
    static constexpr std::size_t blockBytes = 64 * 1024;
    struct SpillWriter {
        std::ofstream stream;
        std::array<char, blockBytes> raw, packed;
        std::size_t used{};

        explicit SpillWriter(const std::filesystem::path& path) {
            stream.exceptions(std::ios::badbit | std::ios::failbit);
            stream.open(path, StagedFile::streamMode);
        }
        void flush() {
            if (!used) return;
            const auto bytes = ZSTD_compress(packed.data(), used, raw.data(), used, -2);
            const bool compressed = bytes < used;
            const auto length = static_cast<std::uint32_t>(compressed ? bytes : used);
            const auto decoded = static_cast<std::uint32_t>(used);
            stream.write(reinterpret_cast<const char*>(&length), sizeof(length));
            stream.write(reinterpret_cast<const char*>(&decoded), sizeof(decoded));
            stream.write(compressed ? packed.data() : raw.data(), length);
            used = 0;
        }
        void append(const char* data, std::size_t bytes) {
            while (bytes) {
                const auto count = std::min(bytes, blockBytes - used);
                std::memcpy(raw.data() + used, data, count);
                used += count;
                data += count;
                bytes -= count;
                if (used == blockBytes) flush();
            }
        }
    };

    struct SpillReader : std::streambuf {
        std::ifstream input;
        std::array<char, blockBytes> raw, packed;
        explicit SpillReader(const std::filesystem::path& path) : input(path, std::ios::binary) {
            input.exceptions(std::ios::badbit | std::ios::failbit);
        }
        int_type underflow() override {
            if (input.eof() || input.peek() == traits_type::eof()) return traits_type::eof();
            std::uint32_t length{}, decoded{};
            input.read(reinterpret_cast<char*>(&length), sizeof(length));
            input.read(reinterpret_cast<char*>(&decoded), sizeof(decoded));
            if (!length || length > decoded || decoded > blockBytes) feature_model_codec::invalidModel();
            if (length == decoded) input.read(raw.data(), length);
            else {
                input.read(packed.data(), length);
                if (ZSTD_decompress(raw.data(), decoded, packed.data(), length) != decoded) feature_model_codec::invalidModel();
            }
            setg(raw.data(), raw.data(), raw.data() + decoded);
            return traits_type::to_int_type(*gptr());
        }
    };
public:
    explicit NormalizedSpool(const std::filesystem::path& workspace, std::size_t recordBufferBytes = 0)
        : path_(workspace / "records"), capacity_(std::max(bufferSize, recordBufferBytes)) {}
    std::size_t largestGeometry() const { return largest_.geometry; }

    template<class Read>
    DatasetMetadata write(const Read& read) {
        // The reservation lives through both replays. Keep whole records in
        // the prefix so a dense chart only writes its overflow to disk.
        std::unique_ptr<SpillWriter> output;
        const auto append = [&](const void* bytes, std::size_t size) {
            const auto* data = static_cast<const char*>(bytes);
            if (output) output->append(data, size);
            else {
                std::memcpy(buffer_.get() + used_, data, size);
                used_ += size;
            }
        };
        using namespace feature_model_codec;
        ModelWriter writer;
        auto metadata = read([&](const ChartFeature& record) {
            if (record.geometry.size() > maxDecodedBytes) invalidModel();
            writer.clear(maxDecodedBytes - record.geometry.size());
            writer.byte(static_cast<std::uint8_t>(record.kind));
            writer.name(record.sourceType);
            writer.name(record.type);
            writer.string(record.sourceId);
            writer.name(record.conversion);
            writeFeatureModel(writer, record);
            writer.list(record.links, [&](const FeatureLink& link) {
                writer.byte(static_cast<std::uint8_t>(link.kind));
                writer.name(link.targetLayer);
                writer.string(link.targetId);
                writer.name(link.association);
                writer.name(link.role);
            });
            const auto& payload = writer.data();
            if (payload.size() > std::numeric_limits<std::uint32_t>::max()) invalidModel();
            const Lengths length{static_cast<std::uint32_t>(payload.size()),
                                 static_cast<std::uint32_t>(record.geometry.size())};
            if (!file_ && sizeof(length) + payload.size() + record.geometry.size() > capacity_ - used_) {
                memoryRecords_ = count_;
                file_.emplace(path_);
                output = std::make_unique<SpillWriter>(file_->path());
            }
            append(&length, sizeof(length));
            append(payload.data(), payload.size());
            if (length.geometry) append(record.geometry.data(), length.geometry);
            largest_.fields = std::max(largest_.fields, length.fields);
            largest_.geometry = std::max(largest_.geometry, length.geometry);
            ++count_;
        });
        if (output) {
            output->flush();
            output->stream.close();
        }
        return metadata;
    }

    template<class Consume>
    void read(const Consume& consume, std::stop_token stop, std::optional<RecordKind> selected = {},
              const ChartClassFilter& select = {}, std::stop_token replayStop = {}) const {
        // Indexing and portrayal can replay concurrently. Only the immutable
        // byte range is shared, each reader has its own cursor.
        struct Cursor : std::streambuf {
            Cursor(char* data, std::size_t size) {
                if (data) setg(data, data, data + size);
            }
        } cursor(buffer_.get(), used_);
        std::unique_ptr<SpillReader> disk;
        std::istream input(&cursor);
        input.exceptions(std::ios::badbit);
        using namespace feature_model_codec;
        FeatureVocabulary vocabulary;
        Bytes payload;
        const auto kind = [](ModelReader& reader) {
            const auto value = reader.byte();
            if (value > static_cast<std::uint8_t>(RecordKind::spatial)) invalidModel();
            return static_cast<RecordKind>(value);
        };
        const auto skip = [&](std::streamsize bytes) {
            if (!input.ignore(bytes) || input.gcount() != bytes) {
                throw std::runtime_error("Truncated normalized ENC record");
            }
        };
        for (std::size_t index = 0; index < count_; ++index) {
            if (stop.stop_requested() || replayStop.stop_requested()) throw std::runtime_error("ENC record replay canceled");
            if (file_ && index == memoryRecords_) {
                disk = std::make_unique<SpillReader>(file_->path());
                input.rdbuf(disk.get());
            }
            Lengths length{};
            if (!input.read(reinterpret_cast<char*>(&length), sizeof(length)) || !length.fields ||
                length.fields > largest_.fields || length.geometry > largest_.geometry) {
                throw std::runtime_error("Invalid normalized ENC record length");
            }
            if (selected) {
                const auto recordKind = input.peek();
                if (recordKind < 0 || recordKind > static_cast<int>(RecordKind::spatial)) invalidModel();
                if (recordKind != static_cast<int>(*selected)) {
                    skip(static_cast<std::streamsize>(length.fields) + length.geometry);
                    continue;
                }
            }
            payload.resize(length.fields);
            if (!input.read(reinterpret_cast<char*>(payload.data()), payload.size())) {
                throw std::runtime_error("Truncated normalized ENC record");
            }
            ModelReader reader(payload, nullptr, maxDecodedBytes - length.geometry);
            ChartFeature record;
            record.kind = kind(reader);
            record.sourceType = reader.name();
            record.type = reader.name();
            if (select && !select(record.sourceType, record.type)) {
                if (length.geometry) skip(length.geometry);
                continue;
            }
            record.sourceId = reader.string();
            record.conversion = reader.name();
            readFeatureModel(reader, record);
            record.links = reader.list([&] {
                return FeatureLink{kind(reader), reader.name(), reader.string(), reader.name(), reader.name()};
            });
            reader.finish();
            record.geometry.resize(length.geometry);
            if (length.geometry && !input.read(reinterpret_cast<char*>(record.geometry.data()), length.geometry)) {
                throw std::runtime_error("Truncated normalized ENC geometry");
            }
            consume(record, index + 1);
        }
        if (input.peek() != std::char_traits<char>::eof()) {
            throw std::runtime_error("Unexpected data after the normalized ENC records");
        }
    }

private:
    static constexpr std::size_t bufferSize = 64 * 1024;
    std::filesystem::path path_;
    std::optional<StagedFile> file_;
    const std::size_t capacity_;
    std::unique_ptr<char[]> buffer_ = std::make_unique_for_overwrite<char[]>(capacity_);
    std::size_t used_{};
    std::size_t memoryRecords_{};
    Lengths largest_{};
    std::size_t count_{};
};

ChartRecordSource spoolSource(DatasetMetadata metadata, std::shared_ptr<const NormalizedSpool> spool,
                              std::stop_token stop) {
    return {std::move(metadata), [spool, stop](const ChartRecordConsumer& consume) {
        spool->read([&](const ChartFeature& record, std::size_t) { consume(record); }, stop);
    }, [spool, stop](RecordKind selected, const IndexedChartRecordConsumer& consume, const ChartClassFilter& select) {
        spool->read(consume, stop, selected, select);
    }, [spool = std::move(spool), stop](std::span<const std::string_view> types, ChartRecordLinks,
                                        const IndexedChartRecordConsumer& consume, std::stop_token replayStop) {
        spool->read(consume, stop, {}, [&](std::string_view source, std::string_view) {
            return std::ranges::find(types, source) != types.end();
        }, replayStop);
    }};
}

OGRFieldType gdalType(const AttributeValue& value, bool numericListsAsString) {
    return std::visit([&]<typename T>(const T&) {
        if constexpr (std::is_same_v<T, std::int64_t>) return OFTInteger64;
        if constexpr (std::is_same_v<T, double>) return OFTReal;
        if constexpr (std::is_same_v<T, bool>) return OFTInteger;
        if constexpr (std::is_same_v<T, std::vector<double>>) return numericListsAsString ? OFTString : OFTRealList;
        if constexpr (std::is_same_v<T, std::vector<std::int64_t>>) return numericListsAsString ? OFTString : OFTIntegerList;
        if constexpr (std::is_same_v<T, std::vector<std::string>>) return OFTStringList;
        return OFTString;
    }, value);
}

void writeField(OGRFeature& row, int index, const AttributeValue& value, OGRFieldType type) {
    std::visit([&]<typename T>(const T& field) {
        if constexpr (std::is_same_v<T, std::shared_ptr<const SharedField>>) {
            writeField(row, index, field->value, type);
        } else if constexpr (std::is_same_v<T, std::monostate>) {
            row.SetFieldNull(index);
        } else if constexpr (std::is_same_v<T, std::int64_t>) {
            row.SetField(index, static_cast<GIntBig>(field));
        } else if constexpr (std::is_same_v<T, double>) {
            row.SetField(index, field);
        } else if constexpr (std::is_same_v<T, bool>) {
            row.SetField(index, field ? 1 : 0);
        } else if constexpr (std::is_same_v<T, std::string>) {
            row.SetField(index, field.c_str());
        } else if constexpr (std::is_same_v<T, std::vector<std::string>>) {
            std::vector<const char*> list;
            list.reserve(field.size() + 1);
            for (const auto& item : field) list.push_back(item.c_str());
            list.push_back(nullptr);
            row.SetField(index, list.data());
        } else {
            if (type == OFTString) {
                row.SetField(index, attributeText(value).c_str());
            } else if constexpr (std::is_same_v<T, std::vector<std::int64_t>>) {
                const std::vector<int> list(field.begin(), field.end());
                row.SetField(index, static_cast<int>(list.size()), list.data());
            } else {
                row.SetField(index, static_cast<int>(field.size()), field.data());
            }
        }
    }, value);
}

} // namespace

void normalizeOseaSoundingCodes(ChartFeature& feature) {
    for (auto& field : feature.sourceAttributes) {
        if (field.code != "QUASOU" && field.code != "TECSOU" && field.code != "STATUS") continue;
        const auto* mapped = s57Attribute(field.code);
        if (!mapped || mapped->kind != ValueKind::list) continue;
        // OGR renders list fields as (count:v1,v2). Keep the original
        // spelling on the source record and normalize only the portrayal.
        auto codes = field;
        if (const auto* raw = std::get_if<std::string>(&field.value()); raw && raw->starts_with('(')) {
            const auto colon = raw->find(':');
            if (colon == std::string::npos || !raw->ends_with(')')) continue;
            const auto count = unsignedField(std::string_view(*raw).substr(1, colon - 1));
            auto text = raw->substr(colon + 1, raw->size() - colon - 2);
            if (count != 1 + std::count(text.begin(), text.end(), ',')) continue;
            codes = FeatureAttribute(field.code, std::move(text));
        }
        feature.attributes.push_back(normalizeS57Codes(codes, FeatureName(std::string_view(mapped->target)),
                                                       field.code == "TECSOU"));
    }
}

void normalizeS57Record(ChartFeature& feature) {
    normalizeS57(feature, false, false);
    s57Links(feature);
    feature.scaleMinimum = scalar(featureAttribute(feature.attributes, "scaleMinimum"));
    feature.scaleMaximum = scalar(featureAttribute(feature.attributes, "scaleMaximum"));
}

void linkS57Record(ChartFeature& record) { s57Links(record); }

void setFeatureGeometry(ChartFeature& feature, const OGRGeometry& geometry) { readGeometry(feature, geometry); }

GdalChart openChartDataset(const std::filesystem::path& path, EncStandard standard) {
    registerGdalDrivers();
    const auto* name = standard == EncStandard::s101 ? "S101" : "S57";
    if (!GetGDALDriverManager()->GetDriverByName(name)) {
        throw std::runtime_error("Cannot open " + path.string() + ". GDAL was built without the " + name +
                                 " vector driver" + (standard == EncStandard::s101 ? ", which needs GDAL 3.14 or newer" : ""));
    }
    if (standard == EncStandard::s101) return openS101Dataset(path);
    const char* const drivers[]{name, nullptr};
    // GDAL's S-57 list tokenizer discards empty tokens. NATSUR and NATQUA use
    // positional blanks to align the surface and its qualifier on each layer.
    const char* const options[]{"UPDATES=APPLY", "RECODE_BY_DSSI=ON", "RETURN_LINKAGES=ON",
        "RETURN_PRIMITIVES=ON", "LNAM_REFS=ON", "PRESERVE_EMPTY_NUMBERS=ON", "LIST_AS_STRING=ON", nullptr};
    GdalChart dataset(static_cast<GDALDataset*>(GDALOpenEx(chart::platform::narrow(path).c_str(), GDAL_OF_VECTOR | GDAL_OF_VERBOSE_ERROR,
                                                        drivers, options, nullptr)), GDALClose);
    if (!dataset) {
        throw std::runtime_error("Cannot open S57 cell " + path.string() +
                                 " (" + CPLGetLastErrorMsg() + ")");
    }
    return dataset;
}

ChartDataset readChartDataset(GDALDataset& input, const std::filesystem::path& path, EncStandard standard,
                              std::stop_token stop) {
    ChartDataset dataset;
    dataset.metadata = readDatasetRecords(input, path, standard, stop, [&](ChartFeature record) {
        dataset.features.push_back(std::move(record));
    });
    return dataset;
}

ChartDataset readChartDataset(const std::filesystem::path& path, std::stop_token stop) {
    const auto standard = isS101Cell(path) ? EncStandard::s101 : EncStandard::s57;
    auto input = openChartDataset(path, standard);
    return readChartDataset(*input, path, standard, stop);
}

ChartRecordSource spoolOseaDataset(const std::filesystem::path& path, const std::filesystem::path& workspace,
                                  std::stop_token stop, std::optional<OseaWindow> window,
                                  std::size_t* largestGeometry, std::size_t recordBufferBytes,
                                  const std::string& depthTile) {
    auto spool = std::make_shared<NormalizedSpool>(workspace, recordBufferBytes);
    auto metadata = spool->write([&](const auto& append) {
        return readOseaRecords(path, append, stop, window, depthTile);
    });
    if (largestGeometry) *largestGeometry = spool->largestGeometry();
    return spoolSource(std::move(metadata), std::move(spool), stop);
}

ChartRecordSource spoolChartRecords(const ChartRecordReader& read, const std::filesystem::path& workspace,
                                   std::stop_token stop, std::size_t recordBufferBytes) {
    auto spool = std::make_shared<NormalizedSpool>(workspace, recordBufferBytes);
    auto metadata = spool->write([&](const auto& append) { return read(append); });
    return spoolSource(std::move(metadata), std::move(spool), stop);
}

ChartRecordSource spoolChartDataset(const std::filesystem::path& path, const std::filesystem::path& workspace,
                                   std::stop_token stop, std::size_t recordBufferBytes) {
    if (stop.stop_requested()) throw std::runtime_error("ENC ingestion canceled");
    const auto standard = isS101Cell(path) ? EncStandard::s101 : EncStandard::s57;
    auto input = openChartDataset(path, standard);
    auto spool = std::make_shared<NormalizedSpool>(workspace, recordBufferBytes);
    auto metadata = spool->write([&](const auto& append) {
        return readDatasetRecords(*input, path, standard, stop, append);
    });
    return spoolSource(std::move(metadata), std::move(spool), stop);
}

ChartRecordSource spoolS57ChartDataset(const std::filesystem::path& path, const std::filesystem::path& workspace,
                                      std::size_t workingBytes, std::stop_token stop, std::size_t recordBufferBytes) {
    registerGdalDrivers();
    auto spool = std::make_shared<NormalizedSpool>(workspace, recordBufferBytes);
    auto metadata = spool->write([&](const auto& append) {
        std::optional<DatasetMetadata> metadata;
        visitS57Slices(path, workspace, workingBytes, stop,
                       [&](const auto& slice, const S57SliceSelection& selected) {
            auto input = openChartDataset(slice, EncStandard::s57);
            auto fields = readDatasetRecords(*input, slice, EncStandard::s57, stop, [&](const ChartFeature& record) {
                const auto id = featureAttribute(record.sourceAttributes, "RCID");
                if (!id) throw std::runtime_error("Missing S-57 record ID");
                auto kind = 100U;
                if (record.kind == RecordKind::spatial) {
                    kind = static_cast<unsigned>(scalar(featureAttribute(record.sourceAttributes, "RCNM")));
                }
                if (selected(kind, static_cast<std::uint32_t>(scalar(id)))) append(record);
            });
            if (!metadata) metadata.emplace(std::move(fields));
            else if (metadata->edition != fields.edition || metadata->update != fields.update) {
                throw std::runtime_error("Inconsistent update sequence between S-57 preparation slices");
            }
        });
        if (!metadata) throw std::runtime_error("No metadata returned by S-57 preparation");
        return std::move(*metadata);
    });
    return spoolSource(std::move(metadata), std::move(spool), stop);
}

std::string datasetIssueDate(const DatasetMetadata& metadata) {
    return valueText(metadata.sourceAttributes, metadata.standard == EncStandard::s57 ? "DSID_ISDT" : "DATASET_REFERENCE_DATE");
}

DatasetMetadata readChartMetadata(GDALDataset& dataset, const std::filesystem::path& path, EncStandard standard) {
    return readMetadata(dataset, path, standard);
}

std::string_view portrayalAcronym(const ChartFeature& feature, EncStandard standard, bool inland24) {
    if (standard == EncStandard::s101) return s101FeatureAcronym(feature.type);
    // The stored type proves that ingestion identified the Inland profile.
    // Placeholder records from existing indexes retain the original OBJL.
    if (const auto* object = inlandObject(feature);
        object && (object->type == feature.type || (inland24 && feature.type.starts_with("InlandEncObject:")))) {
        return object->portrayalFallback;
    }
    if (feature.type.starts_with("InlandEncObject:")) return {};
    return feature.sourceType;
}

PortrayalRecord makePortrayalRecord(const ChartFeature& feature) {
    auto* definition = new OGRFeatureDefn(feature.sourceType.c_str());
    definition->Reference();
    for (const auto& field : feature.sourceAttributes) {
        if (definition->GetFieldIndex(field.code.c_str()) < 0) {
            OGRFieldDefn descriptor(field.code.c_str(), gdalType(field.value(), portrayAsString(field.code)));
            definition->AddFieldDefn(&descriptor);
        }
    }
    PortrayalRecord row(OGRFeature::CreateFeature(definition), OGRFeature::DestroyFeature);
    definition->Release();
    if (!row) throw std::runtime_error("Cannot create chart portrayal record");
    if (auto geometry = featureGeometry(feature)) row->SetGeometryDirectly(geometry.release());
    for (const auto& field : feature.sourceAttributes) {
        const auto index = row->GetFieldIndex(field.code.c_str());
        if (index >= 0) writeField(*row, index, field.value(), row->GetFieldDefnRef(index)->GetType());
    }
    return row;
}

} // namespace chart
