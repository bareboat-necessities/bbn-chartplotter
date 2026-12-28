/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "enc/s101_reader.hpp"

#include "enc/iso8211.hpp"
#include "enc/s101_text.hpp"
#include "enc/s101_updates.hpp"
#include "enc/s57_crosswalk.hpp"
#include "platform/files.hpp"
#include "portrayal/scene.hpp"

#include <cpl_conv.h>
#include <cpl_vsi.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <ranges>
#include <span>
#include <stdexcept>

namespace chart {
namespace {

bool contains(std::string_view text, std::string_view part) { return text.find(part) != text.npos; }

constexpr const char* catalogueOption = "GDAL_S101_FEATURE_CATALOG";

// GDAL reads the feature catalogue once per process, on the first S-101
// chart. It looks for the edition it was released with first and may download
// one last, so answer the search and keep the option set in every case.
class CatalogueSearch {
public:
    CatalogueSearch() {
        [[maybe_unused]] static const bool configured = [] {
            if (CPLGetConfigOption(catalogueOption, nullptr)) return true;
            const std::string file = chart::platform::narrow(chart::platform::packagedFile("101_Feature_Catalogue_2.1.0.xml", {
                CHART_API_S101_CATALOGUE_PATH, CHART_API_BUILD_S101_CATALOGUE_PATH}));
            CPLSetConfigOption(catalogueOption, file.empty() ? "NO" : file.c_str());
            return true;
        }();
        CPLPushFileFinder([](const char*, const char* name) -> const char* {
            const auto* catalogue = CPLGetConfigOption(catalogueOption, "");
            VSIStatBufL status;
            return std::string_view(name).starts_with("101_Feature_Catalogue") && VSIStatL(catalogue, &status) == 0
                ? catalogue : nullptr;
        });
    }
    ~CatalogueSearch() { CPLPopFileFinder(); }
    CatalogueSearch(const CatalogueSearch&) = delete;
    CatalogueSearch& operator=(const CatalogueSearch&) = delete;
};

// GDAL applies .001 and the files after it, whatever they contain. Give it a
// directory with exactly the wanted files unless the original already is one.
// Some edition 1.1 producers also wrote repeated subfields as {b11} where
// ISO 8211 and later editions have (b11). GDAL reads only the standard form.
class DriverInput {
public:
    DriverInput(std::span<const S101File> files, bool moreFiles) : path_(files.front().path) {
        bool usable = files.size() == 1 || !moreFiles;
        for (std::size_t index = 0; index < files.size(); ++index) {
            usable = usable && !files[index].testLayout && files[index].number == index;
        }
        if (usable) return;
        static std::atomic<unsigned> serial;
        directory_ = "/vsimem/chart_api-s101-" + std::to_string(++serial);
        path_ = std::filesystem::path(directory_) / path_.filename();
        for (std::size_t index = 0; index < files.size(); ++index) {
            auto target = path_;
            target.replace_extension(updateExtension(static_cast<unsigned>(index)));
            copyChartFile(files[index].path, target);
            if (files[index].testLayout) standardize(target);
        }
    }
    // The driver holds the files it still reads.
    ~DriverInput() { if (!directory_.empty()) VSIRmdirRecursive(directory_.c_str()); }
    DriverInput(const DriverInput&) = delete;
    DriverInput& operator=(const DriverInput&) = delete;

    [[nodiscard]] std::string path() const { return chart::platform::narrow(path_); }

private:
    static void standardize(const std::filesystem::path& path) {
        vsi_l_offset size{};
        auto* bytes = VSIGetMemFileBuffer(chart::platform::narrow(path).c_str(), &size, FALSE);
        const std::string_view header(reinterpret_cast<const char*>(bytes), std::min<vsi_l_offset>(size, 5));
        std::size_t length{};
        std::from_chars(header.data(), header.data() + header.size(), length);
        const std::span fields(bytes, std::min<std::size_t>(length, size));
        std::ranges::replace(fields, '{', '(');
        std::ranges::replace(fields, '}', ')');
    }

    std::filesystem::path path_;
    std::string directory_;
};

// Return the text between two markers. An empty end selects the remainder.
std::optional<std::string_view> between(std::string_view text, std::string_view begin, std::string_view end = {}) {
    auto first = text.find(begin);
    if (first == text.npos) return {};
    first += begin.size();
    const auto last = end.empty() ? text.size() : text.find(end, first);
    if (last == text.npos) return {};
    return text.substr(first, last - first);
}

std::string withoutRepetition(std::string_view format) {
    std::string result(format);
    std::erase_if(result, [](char character) { return std::string_view("(){}*").find(character) != std::string_view::npos; });
    return result;
}

// The driver prefixes its source position and appends a hint.
std::string_view driverText(std::string_view message) {
    if (const auto position = message.find("()): "); position != message.npos) message.remove_prefix(position + 5);
    return message.substr(0, message.find('\n'));
}

GdalChart openWith(const std::string& path, const char* const* options) {
    const char* const drivers[]{"S101", nullptr};
    return {static_cast<GDALDataset*>(GDALOpenEx(path.c_str(), GDAL_OF_VECTOR | GDAL_OF_VERBOSE_ERROR,
                                                 drivers, options, nullptr)), GDALClose};
}

} // namespace

std::optional<std::string> s101EditionDifference(std::string_view message) {
    message = driverText(message);
    const auto name = [](std::string_view text) { return std::optional<std::string>(text); };

    if (contains(message, "is not referenced in the feature catalog")) {
        if (const auto type = between(message, " type ", " is not")) return name(*type);
    }
    if (const auto type = between(message, " not expected in ")) {
        if (const auto attribute = between(message, "attribute code ", " not expected")) {
            return std::string(*attribute) + " (" + std::string(type->substr(type->rfind(' ') + 1)) + ')';
        }
    }
    if (const auto attribute = between(message, "does not belong to enumeration of attribute code ")) {
        if (const auto value = between(message, "value ", " does not")) {
            return std::string(*attribute) + '=' + std::string(*value);
        }
    }
    if (contains(message, "not allowed by the feature catalog")) {
        const auto type = between(message, "Features of ", " contain");
        if (const auto primitive = between(message, "with primitive ", ",")) {
            return std::string(type.value_or("")) + " (" + std::string(*primitive) + ')';
        }
    }
    if (contains(message, "is nominally handled")) return name(between(message, "'", "'").value_or(""));
    // Record layouts of another S-100 edition.
    if (contains(message, "For format controls of field definition")) {
        const auto actual = between(message, "got '", "'");
        const auto expected = between(message, "whereas '", "'");
        if (actual && expected && withoutRepetition(*actual) == withoutRepetition(*expected)) return name({});
    }
    for (const auto layout : {"Unknown field definition ", "is not an allowed child of a registered",
                              "is not at official value", "has a different value "}) {
        if (contains(message, layout)) return name({});
    }
    // Edition 1.1 converters numbered attributes per parent.
    if (contains(message, "for ATIX subfield. Expected ")) return name({});
    return {};
}

S101ReaderMessages::S101ReaderMessages() {
    CPLPushErrorHandlerEx([](CPLErr severity, CPLErrorNum code, const char* text) {
        if (severity >= CE_Warning) static_cast<S101ReaderMessages*>(CPLGetErrorHandlerUserData())->add(text);
        else CPLDefaultErrorHandler(severity, code, text);
    }, this);
}

S101ReaderMessages::~S101ReaderMessages() { CPLPopErrorHandler(); }

void S101ReaderMessages::add(std::string_view message) {
    any_ = true;
    if (first_.empty()) first_ = driverText(message);
    const auto difference = s101EditionDifference(message);
    if (!difference) {
        if (damage_.empty()) damage_ = driverText(message);
    } else if (!difference->empty() && std::ranges::find(names_, *difference) == names_.end()) {
        names_.push_back(*difference);
    }
}

std::string S101ReaderMessages::names() const {
    std::string result;
    for (const auto& name : names_) result += (result.empty() ? "" : ", ") + name;
    return result;
}

bool isS101Cell(const std::filesystem::path& path) {
    // The ISO 8211 DDR identifies the dialect through the DSID structure,
    // so renaming an unencrypted S-101 cell does not change detection.
    try {
        Iso8211Records records(path, 1024 * 1024);
        if (records.next() && records.type() == 'L') {
            return contains(records.record(), "RCNM!RCID!ENSP!ENED!PRSP!PRED!PROF!DSNM");
        }
    } catch (const std::runtime_error&) {
        // The name still tells an encrypted chart from other files.
    }
    return isS101FileName(path.stem().string());
}

namespace {

GdalChart openFiles(std::span<const S101File> files, bool moreFiles) {
    const DriverInput input(files, moreFiles);
    const auto* updates = files.size() > 1 ? "UPDATES=APPLY" : "UPDATES=IGNORE";
    // GDAL's reader stops at the first difference when it is strict.
    const char* const strict[]{updates, nullptr};
    {
        const S101ReaderMessages messages;
        if (auto dataset = openWith(input.path(), strict)) return dataset;
        if (!messages.editionOnly()) throw std::runtime_error(messages.failure());
    }
    const char* const relaxed[]{updates, "STRICT=NO", nullptr};
    const S101ReaderMessages messages;
    auto dataset = openWith(input.path(), relaxed);
    if (!dataset || !messages.damage().empty()) throw std::runtime_error(messages.failure());
    dataset->SetMetadataItem(s101RelaxedNames.data(), messages.names().c_str());
    return dataset;
}

} // namespace

GdalChart openS101Dataset(const std::filesystem::path& path) {
    auto files = s101Files(path);
    for (auto& file : files) checkS101File(file);
    if (!files.front().readable) {
        throw std::runtime_error("S-101 chart " + path.string() + " is encrypted or damaged. Encrypted charts are not supported");
    }
    auto sequence = s101Sequence(files);
    if (sequence.files.empty()) throw std::runtime_error("S-101 chart " + path.string() + " has no edition number");
    if (sequence.cancelled) throw CancelledChart(path, sequence.files.back());
    const CatalogueSearch catalogue;
    for (;;) {
        try {
            auto dataset = openFiles(sequence.files, files.size() > sequence.files.size());
            const auto& last = sequence.files.back();
            dataset->SetMetadataItem("DATASET_EDITION", (std::to_string(last.edition) + '.' + std::to_string(last.update)).c_str());
            if (!sequence.problem.empty()) dataset->SetMetadataItem(s101UpdateProblem.data(), sequence.problem.c_str());
            return dataset;
        } catch (const std::runtime_error& failure) {
            // Keep the last state that can be read.
            if (sequence.files.size() == 1) {
                throw std::runtime_error("Cannot open S-101 chart " + path.string() + " (" + failure.what() + ')');
            }
            sequence.problem = "Update " + std::to_string(sequence.files.back().number) + " cannot be applied (" + failure.what() + ')';
            sequence.files.pop_back();
        }
    }
}

namespace {

using Rename = std::pair<std::string_view, std::string_view>;

constexpr Rename testEditionTypes[]{
    {"BeaconCardinal", "CardinalBeacon"}, {"BeaconIsolatedDanger", "IsolatedDangerBeacon"},
    {"BeaconLateral", "LateralBeacon"}, {"BeaconSafeWater", "SafeWaterBeacon"},
    {"BeaconSpecialPurposeGeneral", "SpecialPurposeGeneralBeacon"},
    {"BuoyCardinal", "CardinalBuoy"}, {"BuoyEmergencyWreckMarking", "EmergencyWreckMarkingBuoy"},
    {"BuoyInstallation", "InstallationBuoy"}, {"BuoyIsolatedDanger", "IsolatedDangerBuoy"},
    {"BuoyLateral", "LateralBuoy"}, {"BuoySafeWater", "SafeWaterBuoy"},
    {"BuoySpecialPurposeGeneral", "SpecialPurposeGeneralBuoy"},
    {"CollisionRegulationsLimit", "CollisionRegulations"},
    {"RestrictedAreaNavigational", "RestrictedArea"}, {"RestrictedAreaRegulatory", "RestrictedArea"},
};

constexpr Rename testEditionAttributes[]{
    {"displayName", "nameUsage"}, {"sectorExtension", "sectorArcExtension"}, {"textOffsetMm", "textOffsetDistance"},
    {"multiplicityOfFeatures.numberOfFeatures", "numberOfFeatures"},
};

constexpr Rename testEditionRoles[]{
    {"supports", "theEquipment"}, {"supportedBy", "theStructure"}, {"providesInformation", "theInformation"},
    {"defines", "theQualityInformation"}, {"consistsOf", "theComponent"},
};

} // namespace

void renameS101TestEdition(ChartFeature& feature) {
    const auto type = std::ranges::find(testEditionTypes, std::string_view(feature.type), &Rename::first);
    if (type != std::end(testEditionTypes)) feature.type = type->second;
    for (auto& field : feature.attributes) {
        const std::string_view code = field.code;
        const auto rename = std::ranges::find_if(testEditionAttributes, [&](const Rename& item) {
            return code.ends_with(item.first) && (code.size() == item.first.size() ||
                                                  code[code.size() - item.first.size() - 1] == '.');
        });
        if (rename == std::end(testEditionAttributes)) continue;
        auto value = field.value();
        // A name was either displayed or not. The later code 3 means no chart display.
        if (const auto* shown = std::get_if<bool>(&value); shown && rename->first == "displayName") {
            value = std::int64_t{*shown ? 1 : 3};
        }
        field = {FeatureName(std::string(code.substr(0, code.size() - rename->first.size())) + std::string(rename->second)),
                 std::move(value)};
    }
    for (auto& link : feature.links) {
        const auto role = std::ranges::find(testEditionRoles, std::string_view(link.role), &Rename::first);
        if (role != std::end(testEditionRoles)) link.role = role->second;
    }
    // Early datasets name features without a word on their display. Show the first
    // name, and the others in their own language.
    const auto part = [&](std::string_view suffix) {
        return [suffix](const FeatureAttribute& field) {
            return field.code.starts_with("featureName") && field.code.ends_with(suffix);
        };
    };
    if (std::ranges::none_of(feature.attributes, part(".nameUsage"))) {
        std::vector<FeatureAttribute> usages;
        for (const auto& field : feature.attributes | std::views::filter(part(".name"))) {
            const std::string_view code = field.code;
            usages.push_back({FeatureName(std::string(code.substr(0, code.rfind('.'))) + ".nameUsage"),
                              std::int64_t{usages.empty() ? 1 : 2}});
        }
        std::ranges::move(usages, std::back_inserter(feature.attributes));
    }
    // One type covered what S-57 calls mooring facilities. Split it the same way.
    if (feature.type == "MooringWarpingFacility") {
        const auto* category = featureAttribute(feature.attributes, "categoryOfMooringWarpingFacility");
        const EncPoint mooring{0, 0, "MORFAC", {{"CATMOR", category ? attributeText(*category) : ""}}};
        if (const auto* split = s57FeatureType(mooring, 1)) feature.type = split;
    }
}

} // namespace chart
