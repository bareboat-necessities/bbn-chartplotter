/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "enc/s101_vocabulary.hpp"
#include "portrayal/scene.hpp"

#include <deque>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace chart::point_detail {

// One attribute as the feature catalogue names it, for example
// "sectorCharacteristics[1].lightSector[2].colour". Repeated integers share
// one entry, separated by commas. Other repeated values are numbered.
struct RuleAttribute {
    std::string_view path;
    std::string_view text;
    // Without a type, the catalogue supplies both when a rule asks.
    std::optional<AttributeType> type{};
    bool repeats{};
};

// The single form in which every chart standard reaches the portrayal rules.
// It borrows the mark's text and is reused from feature to feature.
class RuleFeature {
public:
    // S-101 attributes pass through. S-57, Inland ENC and OSEA marks are
    // converted here, once, following S-65 Annex B. Members are further
    // S-57 sectors to combine into the first one's feature.
    void read(const EncPoint& point, const char* type, int primitive, std::optional<int> topmark,
              std::span<const EncPoint* const> members = {});

    [[nodiscard]] const char* type() const { return type_; }
    [[nodiscard]] int primitive() const { return primitive_; }
    // Whether the attributes passed through unconverted.
    [[nodiscard]] bool native() const { return native_; }
    [[nodiscard]] std::span<const RuleAttribute> attributes() const { return attributes_; }

private:
    void convert(const EncPoint& point, std::optional<int> topmark, std::span<const EncPoint* const> members);
    void crosswalk(const EncPoint& point);
    void clearance(const EncPoint& point, std::string_view target, std::string_view value);
    void seabed(const EncPoint& point);
    void light(const EncPoint& point);
    void sectors(const EncPoint& point, std::span<const EncPoint* const> members);

    // Rules read the last entry of a path, so later calls refine earlier ones.
    void add(std::string_view path, std::string_view text, std::optional<AttributeType> type = {},
             bool repeats = false) {
        attributes_.push_back({path, text, type, repeats});
    }
    std::string_view own(std::string text) { return owned_.emplace_back(std::move(text)); }
    void integer(std::string_view path, int value) { add(path, own(std::to_string(value)), AttributeType::integer); }
    void real(std::string_view path, std::optional<double> value);
    void real(std::string_view path, double value) { real(path, std::optional(value)); }
    void boolean(std::string_view path, bool value) { add(path, value ? "true" : "false", AttributeType::boolean); }
    void text(std::string_view path, std::string_view value) {
        if (!value.empty()) add(path, value);
    }
    // A complex attribute that the rules expect even when all of its parts are unknown.
    void complex(std::string_view path) { add(path, {}, AttributeType::complex); }
    void integers(std::string_view path, std::string_view values) { add(path, values, AttributeType::integer, true); }

    const char* type_{};
    int primitive_{};
    bool native_{};
    std::vector<RuleAttribute> attributes_;
    std::deque<std::string> owned_;
};

} // namespace chart::point_detail
