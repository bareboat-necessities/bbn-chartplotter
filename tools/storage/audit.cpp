// Counterfactual byte counts using the candidate encoder and real records.
#include "enc/feature_model_codec.hpp"
#include "versions.hpp"

#include <iostream>

int main(int argc, char** argv) {
    using namespace chart;
    using namespace chart::feature_model_codec;
    if (argc != 2) return 2;
    FeatureStore store(argv[1], FeatureStore::Mode::readOnly);
    std::size_t oldKeys{}, keys{}, occurrences{}, beforeSharing{}, inlineValues{}, dictionary{}, bounds{},
                visibilityBytes{}, visibilityCount{}, encodedVisibility{};
    for (const auto& key : versions(argv[1])) {
        const auto stream = store.records(key).value();
        Extensions names;
        ModelWriter writer(&names);
        writer.attributes(stream.metadata.sourceAttributes);
        stream.replay([&](const ChartFeature& record) {
            bounds += record.bounds.has_value();
            writer.clear();
            writeFields(writer, record);
            beforeSharing += writer.data().size();
            writer.clear();
            writer.byte(modelVersion);
            writer.attributes(record.sourceAttributes);
            writer.attributes(record.attributes);
            inlineValues += writer.data().size();
            for (const auto* fields : {&record.sourceAttributes, &record.attributes}) {
                for (const auto& field : *fields) {
                    ++occurrences;
                    writer.clear();
                    writer.name(field.code);
                    keys += writer.data().size();
                    oldKeys += std::string_view(field.code).size() + 8;
                    if (field.code != "osea:visibility") continue;
                    const auto* value = std::get_if<std::string>(&field.value());
                    if (!value) continue;
                    ++visibilityCount;
                    const auto keySize = writer.data().size();
                    writer.clear();
                    writer.attributes({field});
                    encodedVisibility += writer.data().size() - 1 - keySize;
                    writer.clear();
                    writer.byte(static_cast<std::uint8_t>(AttributeTag::text));
                    writer.string(*value);
                    visibilityBytes += writer.data().size();
                }
            }
        });
        dictionary += names.data().size();
    }
    std::cout << "{\"bounds\":" << bounds << ",\"occurrences\":" << occurrences
              << ",\"old_keys\":" << oldKeys << ",\"keys\":" << keys << ",\"dictionary\":" << dictionary
              << ",\"before_sharing\":" << beforeSharing << ",\"inline_values\":" << inlineValues
              << ",\"visibility_count\":" << visibilityCount << ",\"visibility_literal\":" << visibilityBytes
              << ",\"visibility_encoded\":" << encodedVisibility << "}\n";
}
