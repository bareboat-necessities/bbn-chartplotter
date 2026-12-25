/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "enc/feature_model.hpp"

#include <span>
#include <string_view>
#include <vector>

namespace chart {

// One entry of an S-101 text that is repeated by language.
struct LanguageText {
    std::string_view text;
    std::string_view language; // Three letters, or empty.
    int usage{};               // Of a name: 1 is the default display, 2 the display in its language.
};

// All entries in their encoded order. The names are "featureName" and "name",
// or for example "information" and "text". The result borrows the attributes.
std::vector<LanguageText> languageTexts(std::span<const FeatureAttribute> attributes, std::string_view container,
                                        std::string_view part);

// The name that the producer lets the chart draw. Others belong in the panel only.
std::string_view displayedName(std::span<const FeatureAttribute> attributes, std::string_view language);

// The requested language, then English, then the first available entry.
std::string_view preferredText(std::span<const LanguageText> texts, std::string_view language);

// The attributes without the entries in other languages than preferredText would pick.
std::vector<FeatureAttribute> inPreferredLanguage(std::span<const FeatureAttribute> attributes, std::string_view language);

// The attributes of a record in words, one line for each entry of a complex attribute.
std::vector<std::string> describeRecord(std::span<const FeatureAttribute> attributes, std::string_view language);

// The name of a class for people. An OSEA extension such as osea:NoticeMark
// becomes "Notice mark". S-101 names stay as the catalogue writes them.
std::string readableType(std::string_view type);

// The three-letter code of a two-letter interface language, as S-101 uses.
std::string_view s101Language(std::string_view interfaceLanguage);

// Metadata that the reader adds: names that are not in the feature catalogue,
// and why updates were left out.
inline constexpr std::string_view s101RelaxedNames = "BBN_RELAXED_NAMES";
inline constexpr std::string_view s101UpdateProblem = "BBN_UPDATE_PROBLEM";

// Edition 1.x was never operational. Its charts are test data.
bool isS101TestEdition(const DatasetMetadata& metadata);

// What the mariner must know about the dataset. Empty when it is in order.
std::string s101ChartWarning(const DatasetMetadata& metadata);

} // namespace chart
