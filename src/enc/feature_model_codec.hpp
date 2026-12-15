// Copyright (c) 2026 Mikhail Grushinskiy
#pragma once

#include "enc/feature_model.hpp"
#include "enc/storage_symbols.hpp"

#include <algorithm>
#include <bit>
#include <bitset>
#include <cstring>
#include <limits>
#include <unordered_map>

namespace chart::feature_model_codec {

using Bytes = std::vector<std::uint8_t>;
using View = std::span<const std::uint8_t>;
inline constexpr std::uint8_t modelVersion = 1;
inline constexpr std::size_t maxDecodedBytes = 256 * 1024 * 1024;

[[noreturn]] inline void invalidModel() {
    throw std::runtime_error("Invalid chart dataset model payload");
}

// A frozen dictionary is a byte string of length-prefixed UTF-8 names.
// References are byte offsets, so replay and inspection can borrow the
// snapshot directly without rebuilding a map or running per-field queries.
class Extensions {
public:
    static constexpr std::size_t capacity = 16384;
    static constexpr std::size_t entries = 512;
    storage::Symbol intern(std::string_view name);
    const Bytes& data() const { return data_; }
private:
    Bytes data_;
    std::unordered_map<std::string, storage::Symbol> ids_;
};

// Validate once per dataset snapshot. An offset into the spelling itself is
// never a name ID, even when the next bytes look like a valid length and name.
class ExtensionView {
public:
    explicit ExtensionView(View data);
    std::string_view name(std::uint64_t offset) const;
private:
    View data_;
    std::bitset<Extensions::capacity> starts_;
};

enum class AttributeTag : std::uint8_t {
    absent = 0, integer = 1, number = 2, no = 3, text = 4, integers = 5, numbers = 6, strings = 7,
    yes = 8, source = 9, repeatedIntegers = 10, repeatedNumbers = 11, symbol = 12, visibility = 13,
};

// A record must fit the same decoded budget when it is spooled and replayed.
// Count expanded values before inserting bytes or allocating output storage.
class DecodedBudget {
protected:
    static constexpr std::size_t aliasBytes = 64;
    explicit DecodedBudget(std::size_t limit = maxDecodedBytes) : remaining_(std::min(limit, maxDecodedBytes)) {}
    void charge(std::uint64_t count, std::size_t unit = 1) {
        if (count > remaining_ / unit) throw std::runtime_error("Chart record exceeds its decoded byte budget");
        remaining_ -= count * unit;
    }
    void resetBudget(std::size_t limit) { remaining_ = std::min(limit, maxDecodedBytes); }
private:
    std::size_t remaining_;
};

class ModelWriter : private DecodedBudget {
public:
    explicit ModelWriter(Extensions* extensions = nullptr) : extensions_(extensions) {}
    void byte(std::uint8_t value) { output_.push_back(value); }
    void count(std::uint64_t value) {
        while (value >= 128) {
            byte(static_cast<std::uint8_t>(value) | 0x80);
            value >>= 7;
        }
        byte(static_cast<std::uint8_t>(value));
    }
    void number(double value) {
        auto bits = std::bit_cast<std::array<std::uint8_t, 8>>(value);
        if constexpr (std::endian::native == std::endian::big) std::ranges::reverse(bits);
        output_.insert(output_.end(), bits.begin(), bits.end());
    }
    void integer(std::int64_t value) {
        count((static_cast<std::uint64_t>(value) << 1) ^ (0ULL - (value < 0)));
    }
    void bytes(View value) {
        charge(value.size());
        count(value.size());
        output_.insert(output_.end(), value.begin(), value.end());
    }
    void string(std::string_view value) {
        bytes({reinterpret_cast<const std::uint8_t*>(value.data()), value.size()});
    }
    void name(std::string_view value) {
        auto id = storage::symbol(value);
        if (!id && extensions_) id = extensions_->intern(value);
        if (id >= storage::firstExtension) charge(value.size());
        count(id);
        if (!id) string(value);
    }
    template<class T, class Write>
    void list(const std::vector<T>& values, Write write) {
        charge(values.size(), sizeof(T));
        count(values.size());
        for (const auto& value : values) write(value);
    }
    void attributes(const std::vector<FeatureAttribute>& values, std::span<const FeatureAttribute> sources = {});
    const Bytes& data() const { return output_; }
    void clear(std::size_t budget = maxDecodedBytes) {
        output_.clear();
        resetBudget(budget);
    }
    Bytes take() && { return std::move(output_); }
private:
    void tag(AttributeTag value) { byte(static_cast<std::uint8_t>(value)); }
    void attribute(const AttributeValue& value);
    Bytes output_;
    Extensions* extensions_;
};

class ModelReader : private DecodedBudget {
public:
    explicit ModelReader(View bytes, const ExtensionView* extensions = nullptr, std::size_t budget = maxDecodedBytes)
        : DecodedBudget(budget), input_(bytes), extensions_(extensions) {}
    std::uint8_t byte() { return take(1).front(); }
    std::uint64_t count() {
        std::uint64_t value = 0;
        for (unsigned shift = 0; shift <= 63; shift += 7) {
            const auto part = byte();
            if (shift == 63 && part > 1) invalidModel();
            value |= static_cast<std::uint64_t>(part & 127) << shift;
            if (!(part & 128)) {
                if (shift && !part) invalidModel();
                return value;
            }
        }
        invalidModel();
    }
    bool flag() {
        const auto value = byte();
        if (value > 1) invalidModel();
        return value != 0;
    }
    double number() {
        std::array<std::uint8_t, 8> bits;
        std::memcpy(bits.data(), take(bits.size()).data(), bits.size());
        if constexpr (std::endian::native == std::endian::big) std::ranges::reverse(bits);
        return std::bit_cast<double>(bits);
    }
    std::int64_t integer() {
        const auto n = count();
        return std::bit_cast<std::int64_t>((n >> 1) ^ (std::uint64_t{} - (n & 1)));
    }
    std::string_view text() {
        const auto bytes = take(count());
        charge(bytes.size());
        return {reinterpret_cast<const char*>(bytes.data()), bytes.size()};
    }
    FeatureName name();
    std::string string() { return std::string(text()); }
    Bytes bytes() {
        const auto value = take(count());
        charge(value.size());
        return Bytes(value.begin(), value.end());
    }
    template<class Read>
    auto list(Read read) {
        const auto n = count();
        if (n > input_.size()) invalidModel();
        using T = decltype(read());
        charge(n, sizeof(T));
        std::vector<T> values;
        values.reserve(static_cast<std::size_t>(std::min<std::uint64_t>(n, 256)));
        for (std::uint64_t i = 0; i < n; ++i) values.push_back(read());
        return values;
    }
    std::vector<FeatureAttribute> attributes(std::span<FeatureAttribute> sources = {});
    void finish() const { if (!input_.empty()) invalidModel(); }
private:
    View take(std::uint64_t size) {
        if (size > input_.size()) invalidModel();
        const auto chunk = input_.first(static_cast<std::size_t>(size));
        input_ = input_.subspan(chunk.size());
        return chunk;
    }
    AttributeValue attribute(AttributeTag tag);
    View input_;
    const ExtensionView* extensions_;
};

// SQLite stores bounds and scale separately. The transient record spool
// includes them alongside the same versioned, typed attribute stream.
inline void writeFields(ModelWriter& writer, const ChartFeature& feature) {
    writer.byte(modelVersion);
    writer.attributes(feature.sourceAttributes);
    writer.attributes(feature.attributes, feature.sourceAttributes);
}

inline void readFields(ModelReader& reader, ChartFeature& feature) {
    if (reader.byte() != modelVersion) invalidModel();
    feature.sourceAttributes = reader.attributes();
    feature.attributes = reader.attributes(feature.sourceAttributes);
}

inline void writeFeatureModel(ModelWriter& writer, const ChartFeature& feature) {
    writeFields(writer, feature);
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
    readFields(reader, feature);
    feature.bounds.reset();
    if (reader.flag()) feature.bounds = FeatureBounds{reader.number(), reader.number(), reader.number(), reader.number()};
    feature.scaleMinimum = reader.number();
    feature.scaleMaximum = reader.number();
}

inline Bytes encode(const ChartFeature& feature) {
    ModelWriter writer;
    writeFeatureModel(writer, feature);
    return std::move(writer).take();
}

inline void decode(ChartFeature& feature, View payload) {
    ModelReader reader(payload);
    readFeatureModel(reader, feature);
    reader.finish();
}

// Conservative decoded workspace, including capacity growth, string owners,
// normalized aliases and one copy of the input. Independent of varint ratios.
std::size_t fieldWorkspace(std::span<const FeatureAttribute> fields);

} // namespace chart::feature_model_codec
