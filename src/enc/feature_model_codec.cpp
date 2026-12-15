// Copyright (c) 2026 Mikhail Grushinskiy
#include "enc/feature_model_codec.hpp"

namespace chart::feature_model_codec {

storage::Symbol Extensions::intern(std::string_view name) {
    if (name.empty() || name.size() > 255) return 0;
    const auto id = static_cast<storage::Symbol>(storage::firstExtension + data_.size());
    if (ids_.size() >= entries || name.size() + 1 > capacity - data_.size()) {
        const auto it = ids_.find(std::string(name));
        return it == ids_.end() ? 0 : it->second;
    }
    const auto [it, inserted] = ids_.try_emplace(std::string(name), id);
    if (inserted) {
        data_.push_back(static_cast<std::uint8_t>(name.size()));
        data_.insert(data_.end(), name.begin(), name.end());
    }
    return it->second;
}

ExtensionView::ExtensionView(View data) : data_(data) {
    if (data.size() > Extensions::capacity) invalidModel();
    std::size_t entries = 0;
    for (std::size_t offset = 0; offset < data.size();) {
        const auto size = data[offset];
        if (!size || size > data.size() - offset - 1 || ++entries > Extensions::entries) invalidModel();
        starts_.set(offset);
        offset += size + 1;
    }
}

std::string_view ExtensionView::name(std::uint64_t offset) const {
    if (offset >= data_.size() || !starts_[offset]) invalidModel();
    return {reinterpret_cast<const char*>(data_.data() + offset + 1), data_[offset]};
}

FeatureName ModelReader::name() {
    const auto id = count();
    if (!id) return text();
    if (id < storage::firstExtension) return storage::sharedName(static_cast<storage::Symbol>(id));
    if (!extensions_) invalidModel();
    const auto value = extensions_->name(id - storage::firstExtension);
    charge(value.size());
    return value;
}

namespace {
// These two literal spans recur in community visibility annotations.
// Store the varying extent verbatim, including units, punctuation and zeros.
constexpr std::string_view extentMarker = " extent ";
constexpr std::string_view rangeSuffix = "m range 0.000000NM";

bool sameValue(const AttributeValue& a, const AttributeValue& b) {
    if (&a == &b) return true;
    if (a.index() != b.index()) return false;
    if (const auto* number = std::get_if<double>(&a)) {
        return std::bit_cast<std::uint64_t>(*number) == std::bit_cast<std::uint64_t>(std::get<double>(b));
    }
    if (const auto* values = std::get_if<std::vector<double>>(&a)) {
        const auto& other = std::get<std::vector<double>>(b);
        return values->size() == other.size() && (values->empty() ||
            !std::memcmp(values->data(), other.data(), values->size() * sizeof(double)));
    }
    return a == b;
}
} // namespace

void ModelWriter::attributes(const std::vector<FeatureAttribute>& values, std::span<const FeatureAttribute> sources) {
    sources = sources.first(std::min<std::size_t>(sources.size(), 256));
    list(values, [&](const FeatureAttribute& field) {
        name(field.code);
        const auto& value = field.value();
        // Reference only the already encoded source list. A reference can
        // never point at another reference, even for repeated attributes.
        if (value.index() >= 2 && !std::holds_alternative<bool>(value)) {
            for (std::size_t i = 0; i < sources.size(); ++i) {
                if (sameValue(value, sources[i].value())) {
                    charge(aliasBytes);
                    tag(AttributeTag::source);
                    count(i);
                    return;
                }
            }
        }
        if (field.code == "osea:visibility") {
            if (const auto* text = std::get_if<std::string>(&value); text && text->ends_with(rangeSuffix)) {
                const auto stem = std::string_view(*text).substr(0, text->size() - rangeSuffix.size());
                const auto split = stem.find(extentMarker);
                if (split != std::string_view::npos) {
                    if (const auto id = storage::symbol(stem.substr(0, split))) {
                        charge(split + extentMarker.size() + rangeSuffix.size());
                        tag(AttributeTag::visibility);
                        count(id);
                        string(stem.substr(split + extentMarker.size()));
                        return;
                    }
                }
            }
        }
        attribute(value);
    });
}

void ModelWriter::attribute(const AttributeValue& field) {
    std::visit([&]<class T>(const T& value) {
        if constexpr (std::is_same_v<T, std::monostate>) tag(AttributeTag::absent);
        else if constexpr (std::is_same_v<T, bool>) tag(value ? AttributeTag::yes : AttributeTag::no);
        else if constexpr (std::is_same_v<T, std::int64_t>) {
            tag(AttributeTag::integer);
            integer(value);
        } else if constexpr (std::is_same_v<T, double>) {
            tag(AttributeTag::number);
            number(value);
        } else if constexpr (std::is_same_v<T, std::string>) {
            const auto id = value.size() <= 32 ? storage::symbol(value) : 0;
            if (id) {
                charge(value.size());
                tag(AttributeTag::symbol);
                count(id);
            } else {
                tag(AttributeTag::text);
                string(value);
            }
        } else if constexpr (std::is_same_v<T, std::vector<std::string>>) {
            tag(AttributeTag::strings);
            list(value, [&](const auto& item) { string(item); });
        } else if constexpr (std::is_same_v<T, std::vector<std::int64_t>> || std::is_same_v<T, std::vector<double>>) {
            constexpr bool integral = std::is_same_v<T, std::vector<std::int64_t>>;
            const auto emit = [&](auto item) {
                if constexpr (integral) integer(item);
                else number(item);
            };
            if (value.size() > 1 && std::ranges::all_of(value, [&](const auto& item) {
                    return std::bit_cast<std::uint64_t>(item) == std::bit_cast<std::uint64_t>(value.front());
                })) {
                charge(value.size(), sizeof(value.front()));
                tag(integral ? AttributeTag::repeatedIntegers : AttributeTag::repeatedNumbers);
                count(value.size());
                emit(value.front());
            } else {
                tag(integral ? AttributeTag::integers : AttributeTag::numbers);
                list(value, emit);
            }
        } else invalidModel();
    }, field);
}

std::vector<FeatureAttribute> ModelReader::attributes(std::span<FeatureAttribute> sources) {
    return list([&] {
        auto code = name();
        const auto tag = static_cast<AttributeTag>(byte());
        if (tag != AttributeTag::source) return FeatureAttribute{std::move(code), attribute(tag)};
        const auto index = count();
        if (index >= sources.size() || index >= 256) invalidModel();
        // A long source buffer gets shared by alias(). Short copies are
        // bounded by the inline sharing thresholds in FeatureAttribute.
        charge(aliasBytes);
        return sources[index].alias(std::move(code));
    });
}

AttributeValue ModelReader::attribute(AttributeTag tag) {
    switch (tag) {
        case AttributeTag::absent: return std::monostate{};
        case AttributeTag::integer: return integer();
        case AttributeTag::number: return number();
        case AttributeTag::yes: return true;
        case AttributeTag::no: return false;
        case AttributeTag::text: return string();
        case AttributeTag::visibility: {
            const auto id = count();
            if (!id || id >= storage::firstExtension) invalidModel();
            const auto prefix = storage::spelling(static_cast<storage::Symbol>(id));
            const auto extent = text();
            charge(prefix.size() + extentMarker.size() + rangeSuffix.size());
            std::string result;
            result.reserve(prefix.size() + extentMarker.size() + extent.size() + rangeSuffix.size());
            result.append(prefix).append(extentMarker).append(extent).append(rangeSuffix);
            return result;
        }
        case AttributeTag::symbol: {
            const auto id = count();
            if (!id || id >= storage::firstExtension) invalidModel();
            const auto value = storage::spelling(static_cast<storage::Symbol>(id));
            charge(value.size());
            return std::string(value);
        }
        case AttributeTag::integers: return list([&] { return integer(); });
        case AttributeTag::numbers: return list([&] { return number(); });
        case AttributeTag::strings: return list([&] { return string(); });
        case AttributeTag::repeatedIntegers:
        case AttributeTag::repeatedNumbers: {
            const auto n = count();
            if (n < 2) invalidModel();
            charge(n, 8);
            if (tag == AttributeTag::repeatedIntegers) return std::vector<std::int64_t>(n, integer());
            return std::vector<double>(n, number());
        }
        default: invalidModel();
    }
}

std::size_t fieldWorkspace(std::span<const FeatureAttribute> fields) {
    std::size_t size = 0;
    const auto add = [&](std::size_t n, std::size_t unit = 1) {
        if (n > (maxDecodedBytes - size) / unit) invalidModel();
        size += n * unit;
    };
    add(fields.size(), 2 * sizeof(FeatureAttribute) + 128);
    for (const auto& field : fields) {
        add(field.code.text().size(), 2);
        std::visit([&]<class T>(const T& value) {
            // Allow for expanded UTF-8, escaping and text layout during inspection.
            if constexpr (std::is_same_v<T, std::string>) add(value.size(), 16);
            else if constexpr (std::is_same_v<T, std::vector<std::string>>) {
                add(value.size(), 2 * sizeof(std::string) + 32);
                for (const auto& item : value) add(item.size(), 16);
            } else if constexpr (std::is_same_v<T, std::vector<double>> ||
                                 std::is_same_v<T, std::vector<std::int64_t>>) add(value.size(), 24);
        }, field.value());
    }
    return size;
}
} // namespace chart::feature_model_codec
