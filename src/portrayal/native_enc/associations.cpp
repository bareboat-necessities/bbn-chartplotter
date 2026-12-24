/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "enc/s101_text.hpp"
#include "portrayal/native_enc/detail.hpp"

namespace chart {

namespace native_enc_detail {
namespace {

// The catalogue reads information types in the rules of these features only.
constexpr std::string_view information_readers[]{
    "RadarStation", "RadioCallingInPoint", "TrafficSeparationSchemeLanePart",
};

bool reads_information(std::string_view type) {
    return std::ranges::find(information_readers, type) != std::end(information_readers);
}

} // namespace

void append_native(MarkAttributes& output, std::string_view prefix, const FeatureAttribute& field) {
    const auto& value = field.value();
    if (std::holds_alternative<std::monostate>(value)) return;
    const auto path = std::string(prefix) + std::string(std::string_view(field.code));
    if (const auto* texts = std::get_if<std::vector<std::string>>(&value); texts && texts->size() > 1) {
        for (std::size_t i = 0; i < texts->size(); ++i) {
            output.emplace_back(path + '[' + std::to_string(i + 1) + ']', (*texts)[i]);
        }
        return;
    }
    output.emplace_back(path, attributeText(value));
}

NativeAssociations::NativeAssociations(const ChartRecordSource& records, const Projection& projection,
                                       std::string_view language, std::stop_token stop) {
    std::unordered_map<std::string, bool> named; // Whether the chart shows the feature's name.
    std::unordered_set<std::string> referenced;
    const auto copy = [](const ChartFeature& record) {
        MarkAttributes attributes{{"_code", record.type}};
        for (const auto& field : record.attributes) append_native(attributes, {}, field);
        return attributes;
    };
    records.replayKind(RecordKind::feature, [&](const ChartFeature& record, std::size_t) {
        checkPortrayalStop(stop);
        const bool text = record.type == "TextPlacement";
        for (const auto& link : record.links) {
            if (link.association == "TextAssociation") {
                // Either record may name the other one.
                auto& placements = texts_[text ? link.targetId : record.sourceId];
                const auto& placement = text ? record.sourceId : link.targetId;
                if (std::ranges::find(placements, placement) == placements.end()) placements.push_back(placement);
            } else if (link.association == "StructureEquipment") {
                const bool equipment = link.role == "theStructure";
                const auto& structure = equipment ? link.targetId : record.sourceId;
                const auto [found, added] = structures_.try_emplace(equipment ? record.sourceId : link.targetId, structure);
                if (!added && found->second != structure) found->second.clear();
            } else if (link.kind == RecordKind::information && reads_information(record.type)) {
                referenced.insert(link.targetId);
            }
        }
        if (text) {
            const auto geometry = featureGeometry(record);
            if (!geometry || wkbFlatten(geometry->getGeometryType()) != wkbPoint || geometry->IsEmpty()) return;
            const auto position = projection(geometry->toPoint()->getX(), geometry->toPoint()->getY());
            if (!finite(position)) return;
            auto attributes = copy(record);
            attributes.emplace_back("_x", std::to_string(position.x));
            attributes.emplace_back("_y", std::to_string(position.y));
            placements_.emplace(record.sourceId, std::move(attributes));
        } else if (!languageTexts(record.attributes, "featureName", "name").empty()) {
            named.emplace(record.sourceId, !displayedName(record.attributes, language).empty());
        }
    });
    if (!referenced.empty()) {
        records.replayKind(RecordKind::information, [&](const ChartFeature& record, std::size_t) {
            checkPortrayalStop(stop);
            if (referenced.contains(record.sourceId)) information_.emplace(record.sourceId, copy(record));
        });
    }
    // The text of unnamed equipment can place the name of its structure.
    for (const auto& [equipment, structure] : structures_) {
        const auto placed = texts_.find(equipment);
        if (structure.empty() || placed == texts_.end() || texts_.contains(structure) || named.contains(equipment)) continue;
        const auto placement = placements_.find(placed->second.front());
        if (placement == placements_.end()) continue;
        const auto type = std::ranges::find(placement->second, "textType", &MarkAttributes::value_type::first);
        if (type == placement->second.end() || type->second.find('1') == std::string::npos) continue;
        const auto name = named.find(structure);
        if (name != named.end() && name->second) belowName_.insert(equipment);
        texts_.emplace(structure, std::vector{placement->first});
    }
}

const std::string* NativeAssociations::structure(const std::string& equipment) const {
    const auto found = structures_.find(equipment);
    return found == structures_.end() || found->second.empty() ? nullptr : &found->second;
}

void NativeAssociations::attach(EncPoint& point, const ChartFeature& feature) const {
    const auto add = [&](const std::string& path, const MarkAttributes& attributes) {
        for (const auto& [name, value] : attributes) point.attributes.emplace_back(path + name, value);
    };
    if (const auto placed = texts_.find(feature.sourceId); placed != texts_.end()) {
        int index = 0;
        for (const auto& id : placed->second) {
            const auto placement = placements_.find(id);
            if (placement == placements_.end()) continue;
            const auto path = "TextAssociation[" + std::to_string(++index) + "].";
            add(path, placement->second);
            if (belowName_.contains(feature.sourceId)) point.attributes.emplace_back(path + "_rows", "1");
        }
    }
    if (const auto* support = structure(feature.sourceId)) {
        point.attributes.emplace_back("PORTRAYAL_ASSOCIATED_SUPPORT", *support);
        if (feature.type == "DistanceMark") point.attributes.emplace_back("StructureEquipment[1]._role", "theStructure");
    }
    if (!reads_information(feature.type)) return;
    std::unordered_map<std::string_view, int> counts;
    for (const auto& link : feature.links) {
        const auto record = link.kind == RecordKind::information ? information_.find(link.targetId) : information_.end();
        if (record == information_.end()) continue;
        const std::string_view association = link.association;
        const auto path = std::string(association) + '[' + std::to_string(++counts[association]) + "].";
        add(path, record->second);
        point.attributes.emplace_back(path + "_role", std::string(std::string_view(link.role)));
    }
}

} // namespace native_enc_detail

} // namespace chart
