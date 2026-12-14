/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "enc/feature_model.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cstring>
#include <span>
#include <stdexcept>
#include <utility>

namespace chart::feature_model_codec {

// Model payloads use little-endian lengths, tagged attribute values and exact
// IEEE floating point bits. The SQL search projection can round bounds and
// omit non-geographic records independently of the retained source model.
using Bytes = std::vector<std::uint8_t>;

enum class AttributeTag : std::uint8_t {
    absent = 0, integer = 1, number = 2, flag = 3, text = 4, integers = 5, numbers = 6, strings = 7,
};

class ModelWriter {
public:
    void byte(std::uint8_t value) { output_.push_back(value); }
    void word(std::uint64_t value) {
        auto bytes = std::bit_cast<std::array<std::uint8_t, 8>>(value);
        if constexpr (std::endian::native == std::endian::big) std::ranges::reverse(bytes);
        output_.insert(output_.end(), bytes.begin(), bytes.end());
    }
    void number(double value) { word(std::bit_cast<std::uint64_t>(value)); }
    void integer(std::int64_t value) { word(std::bit_cast<std::uint64_t>(value)); }
    void bytes(std::span<const std::uint8_t> value) {
        word(value.size());
        output_.insert(output_.end(), value.begin(), value.end());
    }
    void string(std::string_view value) {
        word(value.size());
        output_.insert(output_.end(), value.begin(), value.end());
    }
    template<class T, class Write>
    void list(const std::vector<T>& values, Write write) {
        word(values.size());
        for (const auto& value : values) write(value);
    }
    void attributes(const std::vector<FeatureAttribute>& values) {
        list(values, [&](const FeatureAttribute& item) {
            string(item.code);
            std::visit([&](const auto& value) {
                if constexpr (!std::is_same_v<std::decay_t<decltype(value)>, std::shared_ptr<const SharedField>>) {
                    attribute(value);
                }
            }, item.value());
        });
    }
    [[nodiscard]] const Bytes& data() const { return output_; }
    void clear() { output_.clear(); }
    Bytes take() && { return std::move(output_); }

private:
    void tag(AttributeTag value) { byte(static_cast<std::uint8_t>(value)); }
    void attribute(const std::shared_ptr<const SharedField>&) = delete;
    void attribute(std::monostate) { tag(AttributeTag::absent); }
    void attribute(std::int64_t value) {
        tag(AttributeTag::integer);
        integer(value);
    }
    void attribute(double value) {
        tag(AttributeTag::number);
        number(value);
    }
    void attribute(bool value) {
        tag(AttributeTag::flag);
        byte(value);
    }
    void attribute(const std::string& value) {
        tag(AttributeTag::text);
        string(value);
    }
    void attribute(const std::vector<std::int64_t>& values) {
        tag(AttributeTag::integers);
        list(values, [&](std::int64_t value) { integer(value); });
    }
    void attribute(const std::vector<double>& values) {
        tag(AttributeTag::numbers);
        list(values, [&](double value) { number(value); });
    }
    void attribute(const std::vector<std::string>& values) {
        tag(AttributeTag::strings);
        list(values, [&](const std::string& value) { string(value); });
    }

    Bytes output_;
};

[[noreturn]] inline void invalidModel() {
    throw std::runtime_error("Invalid chart dataset model payload");
}

class ModelReader {
public:
    explicit ModelReader(const Bytes& bytes) : input_(bytes) {}

    std::uint8_t byte() { return take(1).front(); }
    std::uint64_t word() {
        std::array<std::uint8_t, 8> bytes;
        std::memcpy(bytes.data(), take(bytes.size()).data(), bytes.size());
        if constexpr (std::endian::native == std::endian::big) std::ranges::reverse(bytes);
        return std::bit_cast<std::uint64_t>(bytes);
    }
    bool flag() {
        const auto value = byte();
        if (value > 1) invalidModel();
        return value != 0;
    }
    double number() { return std::bit_cast<double>(word()); }
    std::int64_t integer() { return std::bit_cast<std::int64_t>(word()); }
    std::string_view text() {
        const auto bytes = take(word());
        return {reinterpret_cast<const char*>(bytes.data()), bytes.size()};
    }
    std::string string() { return std::string(text()); }
    Bytes bytes() {
        const auto value = take(word());
        return Bytes(value.begin(), value.end());
    }
    template<class Read>
    auto list(Read read) {
        const auto count = word();
        if (count > input_.size()) invalidModel();
        std::vector<decltype(read())> values;
        // Avoid repeated growth for common short lists without a large initial
        // allocation based on a length that has not yet been decoded.
        values.reserve(static_cast<std::size_t>(std::min<std::uint64_t>(count, 64)));
        for (std::uint64_t i = 0; i < count; ++i) values.push_back(read());
        return values;
    }
    std::vector<FeatureAttribute> attributes() {
        return list([&] { return FeatureAttribute{FeatureName(text()), attribute()}; });
    }
    void finish() const { if (!input_.empty()) invalidModel(); }

private:
    std::span<const std::uint8_t> take(std::uint64_t size) {
        if (size > input_.size()) invalidModel();
        const auto chunk = input_.first(static_cast<std::size_t>(size));
        input_ = input_.subspan(chunk.size());
        return chunk;
    }
    AttributeValue attribute() {
        switch (static_cast<AttributeTag>(byte())) {
            case AttributeTag::absent: return std::monostate{};
            case AttributeTag::integer: return integer();
            case AttributeTag::number: return number();
            case AttributeTag::flag: return flag();
            case AttributeTag::text: return string();
            case AttributeTag::integers: return list([&] { return integer(); });
            case AttributeTag::numbers: return list([&] { return number(); });
            case AttributeTag::strings: return list([&] { return string(); });
            default: invalidModel();
        }
    }

    std::span<const std::uint8_t> input_;
};

inline void writeFeatureModel(ModelWriter& writer, const ChartFeature& feature) {
    writer.attributes(feature.attributes);
    writer.attributes(feature.sourceAttributes);
    writer.byte(feature.bounds.has_value());
    if (feature.bounds) {
        writer.number(feature.bounds->minX);
        writer.number(feature.bounds->minY);
        writer.number(feature.bounds->maxX);
        writer.number(feature.bounds->maxY);
    }
    writer.number(feature.scaleMinimum);
    writer.number(feature.scaleMaximum);
}

inline void readFeatureModel(ModelReader& reader, ChartFeature& feature) {
    feature.attributes = reader.attributes();
    feature.sourceAttributes = reader.attributes();
    // The persistent model remains self-contained. Rejoin only exact values,
    // preserving signed zeros and distinct floating-point bit patterns.
    // Cap the scan for pathological extension lists. The other values
    // remain independent, exactly as they were decoded.
    const auto candidates = std::span(feature.sourceAttributes).first(
        std::min<std::size_t>(feature.sourceAttributes.size(), 256));
    for (auto& field : feature.attributes) {
        if (!field.shareable()) continue;
        for (auto& source : candidates) {
            if (field.value() != source.value()) continue;
            if (const auto* numbers = std::get_if<std::vector<double>>(&field.value())) {
                const auto& other = std::get<std::vector<double>>(source.value());
                if (std::memcmp(numbers->data(), other.data(), numbers->size() * sizeof(double))) continue;
            }
            field = source.alias(field.code);
            break;
        }
    }
    if (reader.flag()) {
        feature.bounds = FeatureBounds{reader.number(), reader.number(), reader.number(), reader.number()};
    }
    feature.scaleMinimum = reader.number();
    feature.scaleMaximum = reader.number();
}

inline Bytes encode(const ChartFeature& feature) {
    ModelWriter writer;
    writeFeatureModel(writer, feature);
    return std::move(writer).take();
}

inline void decode(ChartFeature& feature, const Bytes& payload) {
    ModelReader reader(payload);
    readFeatureModel(reader, feature);
    reader.finish();
}

} // namespace chart::feature_model_codec
