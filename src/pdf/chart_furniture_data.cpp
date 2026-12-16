/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "platform/files.hpp"
#include "pdf/chart_furniture_data.hpp"
#include "portrayal/enc.hpp"
#include "util/gdal_registration.hpp"

#include <gdal_priv.h>
#include <ogrsf_frmts.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cmath>
#include <iomanip>
#include <locale>
#include <memory>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string_view>

namespace chart {
namespace {

using Feature = std::unique_ptr<OGRFeature, decltype(&OGRFeature::DestroyFeature)>;
using Geometry = std::unique_ptr<OGRGeometry, decltype(&OGRGeometryFactory::destroyGeometry)>;

Feature next_feature(OGRLayer& layer) {
    return Feature(layer.GetNextFeature(), &OGRFeature::DestroyFeature);
}

Geometry own_geometry(OGRGeometry* geometry) {
    return Geometry(geometry, &OGRGeometryFactory::destroyGeometry);
}

int field_index(const OGRFeature& feature, const char* field) {
    const auto index = feature.GetFieldIndex(field);
    return index >= 0 && feature.IsFieldSetAndNotNull(index) ? index : -1;
}

std::string_view string_field(const OGRFeature& feature, const char* field) {
    const auto index = field_index(feature, field);
    return index >= 0 ? std::string_view(feature.GetFieldAsString(index)) : std::string_view{};
}

std::optional<int> positive_field(const OGRFeature& feature, const char* field) {
    const auto index = field_index(feature, field);
    if (index < 0) {
        return std::nullopt;
    }
    const auto value = feature.GetFieldAsInteger(index);
    return value > 0 && value != s57_empty_number ? std::optional{value} : std::nullopt;
}

std::optional<double> real_field(const OGRFeature& feature, const char* field) {
    const auto index = field_index(feature, field);
    if (index < 0) {
        return std::nullopt;
    }
    const auto value = feature.GetFieldAsDouble(index);
    return std::isfinite(value) && value != s57_empty_number ? std::optional{value} : std::nullopt;
}

std::optional<int> parse_integer(std::string_view text) {
    if (text.empty()) {
        return std::nullopt;
    }
    int value{};
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
    return error == std::errc{} && end == text.data() + text.size() ? std::optional{value} : std::nullopt;
}

std::string format_issue_date(std::string_view text) {
    if (text.size() != 8 || !std::ranges::all_of(text, [](char digit) { return digit >= '0' && digit <= '9'; })) {
        return {};
    }
    const auto year = std::chrono::year(*parse_integer(text.substr(0, 4)));
    const auto month = std::chrono::month(*parse_integer(text.substr(4, 2)));
    const auto day = std::chrono::day(*parse_integer(text.substr(6, 2)));
    if (int(year) <= 0 || !(year / month / day).ok()) {
        return {};
    }
    return std::string(text.substr(0, 4)) + '-' + std::string(text.substr(4, 2)) + '-' + std::string(text.substr(6, 2));
}

std::string horizontal_datum(std::optional<int> code) {
    // ENCs use WGS 84 (S-57 Appendix B.1 Table 6.3). Keep any other encoded
    // datum explicit so the legend never silently substitutes WGS 84.
    if (code == 2) return "WGS 84";
    if (code == 1) return "WGS 72";
    return code ? "S-57 horizontal datum " + std::to_string(*code) : "";
}

std::string vertical_datum(std::optional<int> code) {
    // S-57 UOC §2.1.2 and §2.1.3, and the VERDAT attribute enumeration.
    constexpr std::array<std::string_view, 30> names{
        "Mean low water springs", "Mean lower low water springs", "Mean sea level",
        "Lowest low water", "Mean low water", "Lowest low water springs",
        "Approximate mean low water springs", "Indian spring low water", "Low water springs",
        "Approximate lowest astronomical tide", "Nearly lowest low water", "Mean lower low water",
        "Low water", "Approximate mean low water", "Approximate mean lower low water",
        "Mean high water", "Mean high water springs", "High water", "Approximate mean sea level",
        "High water springs", "Mean higher high water", "Equinoctial spring low water",
        "Lowest astronomical tide", "Local datum", "International Great Lakes Datum 1985",
        "Mean water level", "Lower low water large tide", "Higher high water large tide",
        "Nearly highest high water", "Highest astronomical tide",
    };
    if (!code) return {};
    if (*code > 0 && static_cast<std::size_t>(*code) <= names.size()) {
        return std::string(names[*code - 1]);
    }
    return "S-57 vertical datum " + std::to_string(*code);
}

bool valid_area(const OGRGeometry* geometry) {
    return geometry && geometry->getDimension() == 2 && !geometry->IsEmpty() && geometry->IsValid();
}

Geometry cell_coverage(GDALDataset& dataset) {
    auto coverage = own_geometry(nullptr);
    auto* layer = dataset.GetLayerByName("M_COVR");
    if (!layer) {
        return coverage;
    }
    auto exclusions = own_geometry(nullptr);
    for (auto feature = next_feature(*layer); feature; feature = next_feature(*layer)) {
        const auto category = positive_field(*feature, "CATCOV");
        const auto* geometry = feature->GetGeometryRef();
        if ((category != 1 && category != 2) || !valid_area(geometry)) {
            return own_geometry(nullptr);
        }
        auto& shape = category == 1 ? coverage : exclusions;
        shape.reset(shape ? shape->Union(geometry) : geometry->clone());
        if (!shape) {
            return own_geometry(nullptr);
        }
    }
    return coverage && exclusions ? own_geometry(coverage->Difference(exclusions.get())) : std::move(coverage);
}

std::string cell_vertical_datum(OGRLayer* layer, std::optional<int> default_code, const OGRGeometry* coverage) {
    if (!layer) {
        return vertical_datum(default_code);
    }
    auto uncovered = own_geometry(coverage && !coverage->IsEmpty() ? coverage->clone() : nullptr);
    std::set<std::optional<int>> local_codes;
    for (auto feature = next_feature(*layer); feature; feature = next_feature(*layer)) {
        const auto code = positive_field(*feature, "VERDAT");
        const auto* geometry = feature->GetGeometryRef();
        const bool has_area = valid_area(geometry);
        if (has_area && coverage && !geometry->Intersects(coverage)) {
            continue;
        }
        local_codes.insert(code);
        if (has_area && uncovered && !uncovered->IsEmpty()) {
            uncovered.reset(uncovered->Difference(geometry));
        }
    }
    const bool fully_local = uncovered && uncovered->IsEmpty();
    if (fully_local && local_codes.size() == 1) {
        return vertical_datum(*local_codes.begin());
    }
    if (!fully_local) {
        local_codes.erase(default_code);
    }
    if (local_codes.empty()) {
        return vertical_datum(default_code);
    }

    std::string summary;
    if (!fully_local) {
        const auto fallback = vertical_datum(default_code);
        if (!fallback.empty()) {
            summary = fallback + " (default); ";
        }
    }
    summary += "local areas: ";
    for (auto it = local_codes.begin(); it != local_codes.end(); ++it) {
        const auto label = vertical_datum(*it);
        if (it != local_codes.begin()) summary += ", ";
        summary += label.empty() ? "Unspecified" : label;
    }
    return summary;
}

std::optional<EncOrigin> magnetic_position(const OGRFeature& feature) {
    const auto* geometry = feature.GetGeometryRef();
    if (!geometry || geometry->IsEmpty() || wkbFlatten(geometry->getGeometryType()) != wkbPoint) {
        return {};
    }
    const auto* point = geometry->toPoint();
    if (std::abs(point->getX()) <= 180 && std::abs(point->getY()) <= 90) {
        return EncOrigin{point->getX(), point->getY()};
    }
    return {};
}

std::string magnetic_location(const OGRFeature& feature, const std::optional<EncOrigin>& position) {
    if (position) {
        const auto [longitude, latitude] = *position;
        std::ostringstream location;
        location.imbue(std::locale::classic());
        location << std::fixed << std::setprecision(6)
                 << std::abs(latitude) << "° " << (latitude < 0 ? 'S' : 'N') << ", "
                 << std::abs(longitude) << "° " << (longitude < 0 ? 'W' : 'E');
        return std::move(location).str();
    }
    const auto* geometry = feature.GetGeometryRef();
    if (!geometry || geometry->IsEmpty()) return {};
    const auto record = positive_field(feature, "RCID");
    if (geometry->getDimension() != 2) return {};
    const std::string label = "Encoded area";
    return record ? label + " (RCID " + std::to_string(*record) + ')' : label;
}

void read_magnetic_variations(OGRLayer& layer, std::vector<MagneticVariation>& variations) {
    for (auto feature = next_feature(layer); feature; feature = next_feature(layer)) {
        const auto variation = real_field(*feature, "VALMAG");
        if (!variation || std::abs(*variation) > 180) {
            continue;
        }
        const auto text = string_field(*feature, "RYRMGV");
        const auto year = text.size() == 4 ? parse_integer(text) : std::nullopt;
        const auto change = real_field(*feature, "VALACM");
        const auto position = magnetic_position(*feature);
        const auto location = magnetic_location(*feature, position);
        if (location.empty()) continue;
        const MagneticVariation value{*variation, year && *year > 0 ? year : std::nullopt,
                                      change, location, position};
        if (std::ranges::find(variations, value) == variations.end()) {
            variations.push_back(value);
        }
    }
}

} // namespace

ChartFurnitureData read_chart_furniture_data(const std::filesystem::path& base_cell) {
    registerGdalDrivers();
    const char* const drivers[]{"S57", nullptr};
    const char* const options[]{"UPDATES=APPLY", "RECODE_BY_DSSI=ON", "PRESERVE_EMPTY_NUMBERS=ON", nullptr};
    const std::unique_ptr<GDALDataset, decltype(&GDALClose)> dataset(
        static_cast<GDALDataset*>(GDALOpenEx(chart::platform::narrow(base_cell).c_str(), GDAL_OF_VECTOR | GDAL_OF_VERBOSE_ERROR,
                                             drivers, options, nullptr)),
        &GDALClose);
    if (!dataset) {
        throw std::runtime_error("Cannot read S-57 chart information for " + base_cell.string() +
                                 " (" + CPLGetLastErrorMsg() + ')');
    }

    ChartFurnitureData data;
    data.cell_name = base_cell.stem().string();
    if (auto* metadata = dataset->GetLayerByName("DSID")) {
        if (const auto feature = next_feature(*metadata)) {
            auto dataset_name = string_field(*feature, "DSID_DSNM");
            if (dataset_name.ends_with(".000")) dataset_name.remove_suffix(4);
            if (!dataset_name.empty()) data.cell_name = dataset_name;
            data.edition = string_field(*feature, "DSID_EDTN");
            data.update_number = string_field(*feature, "DSID_UPDN");
            data.issue_date = format_issue_date(string_field(*feature, "DSID_ISDT"));
            data.compilation_scale = positive_field(*feature, "DSPM_CSCL");
            data.horizontal_datum = horizontal_datum(positive_field(*feature, "DSPM_HDAT"));
            auto* soundings = dataset->GetLayerByName("M_SDAT");
            auto* heights = dataset->GetLayerByName("M_VDAT");
            const auto coverage = soundings || heights ? cell_coverage(*dataset) : own_geometry(nullptr);
            data.sounding_datum = cell_vertical_datum(soundings, positive_field(*feature, "DSPM_SDAT"), coverage.get());
            data.height_datum = cell_vertical_datum(heights, positive_field(*feature, "DSPM_VDAT"), coverage.get());
        }
    }
    if (auto* magnetic = dataset->GetLayerByName("MAGVAR")) {
        read_magnetic_variations(*magnetic, data.magnetic_variations);
    }
    return data;
}

} // namespace chart
