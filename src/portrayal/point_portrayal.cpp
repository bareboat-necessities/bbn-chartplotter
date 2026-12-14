/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "portrayal/portrayal.hpp"
#include "enc/s57_crosswalk.hpp"
#include "portrayal/chart1_instructions.hpp"
#include "portrayal/feature_names.hpp"
#include "portrayal/portrayal_bundle.hpp"
#include "portrayal/portrayal_dates.hpp"

#include <lua.hpp>
#include <glib.h>

#include <algorithm>
#include <array>
#include <bit>
#include <charconv>
#include <cmath>
#include <iostream>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <numbers>
#include <numeric>
#include <optional>
#include <span>
#include <stdexcept>
#include <thread>
#include <tuple>
#include <unordered_map>
#include <unordered_set>

namespace chart {
namespace {

using namespace std::string_view_literals;

// S-65 Annex B 2.1.0 feature relationships. Branching conversions are below.
// The feature codes name the IHO portrayal modules, which choose the exact SVGs.
constexpr std::pair<std::string_view, const char*> feature_codes[]{
    {"ACHARE", "AnchorageArea"}, {"ACHBRT", "AnchorBerth"}, {"AIRARE", "AirportAirfield"},
    {"BCNCAR", "CardinalBeacon"}, {"BCNISD", "IsolatedDangerBeacon"}, {"BCNLAT", "LateralBeacon"},
    {"BCNSAW", "SafeWaterBeacon"}, {"BCNSPP", "SpecialPurposeGeneralBeacon"},
    {"BERTHS", "Berth"}, {"BOYCAR", "CardinalBuoy"}, {"BOYINB", "InstallationBuoy"},
    {"BOYISD", "IsolatedDangerBuoy"}, {"BOYLAT", "LateralBuoy"}, {"BOYSAW", "SafeWaterBuoy"},
    {"BOYSPP", "SpecialPurposeGeneralBuoy"}, {"BUAARE", "BuiltUpArea"}, {"BUISGL", "Building"},
    {"CGUSTA", "CoastGuardStation"}, {"CHKPNT", "Checkpoint"}, {"CRANES", "Crane"},
    {"CTNARE", "CautionArea"}, {"CTSARE", "CargoTranshipmentArea"}, {"CURENT", "CurrentNonGravitational"},
    {"DAYMAR", "Daymark"}, {"DISMAR", "DistanceMark"},
    {"DMPGRD", "DumpingGround"}, {"FOGSIG", "FogSignal"}, {"FORSTC", "FortifiedStructure"},
    {"FSHFAC", "FishingFacility"}, {"GATCON", "Gate"}, {"GRIDRN", "Gridiron"},
    {"HRBFAC", "HarbourFacility"}, {"HULKES", "Hulk"}, {"LNDARE", "LandArea"},
    {"LNDELV", "LandElevation"}, {"LNDRGN", "LandRegion"}, {"LITFLT", "LightFloat"},
    {"LITVES", "LightVessel"}, {"LOCMAG", "LocalMagneticAnomaly"}, {"LOGPON", "LogPond"},
    {"MAGVAR", "MagneticVariation"}, {"MARCUL", "MarineFarmCulture"}, {"MIPARE", "MilitaryPracticeArea"},
    {"OBSTRN", "Obstruction"}, {"OFSPLF", "OffshorePlatform"}, {"PILBOP", "PilotBoardingPlace"},
    {"PILPNT", "Pile"}, {"PRCARE", "PrecautionaryArea"}, {"PRDARE", "ProductionStorageArea"},
    {"PYLONS", "PylonBridgeSupport"}, {"RADRFL", "RadarReflector"}, {"RADSTA", "RadarStation"},
    {"RAPIDS", "Rapids"}, {"RDOCAL", "RadioCallingInPoint"}, {"RDOSTA", "RadioStation"},
    {"RCTLPT", "RecommendedTrafficLanePart"},
    {"RETRFL", "Retroreflector"}, {"RSCSTA", "RescueStation"}, {"RTPBCN", "RadarTransponderBeacon"},
    {"SBDARE", "SeabedArea"}, {"SEAARE", "SeaAreaNamedWaterArea"}, {"SILTNK", "SiloTank"},
    {"SISTAT", "SignalStationTraffic"}, {"SISTAW", "SignalStationWarning"},
    {"SLCONS", "ShorelineConstruction"}, {"SLOGRD", "SlopingGround"},
    {"SMCFAC", "SmallCraftFacility"}, {"SNDWAV", "Sandwave"}, {"SPLARE", "SeaplaneLandingArea"},
    {"SPRING", "Spring"}, {"SWPARE", "HighConfidenceDepthArea"},
    {"TS_FEB", "TidalStreamFloodEbb"}, {"TS_PAD", "TidalStreamPanelData"},
    {"UWTROC", "UnderwaterAwashRock"}, {"VEGATN", "Vegetation"}, {"WATFAL", "Waterfall"},
    {"WATTUR", "WaterTurbulence"}, {"WEDKLP", "WeedKelp"}, {"WRECKS", "Wreck"},
};

constexpr std::pair<std::string_view, const char*> geometry_codes[]{
    {"ADMARE", "AdministrationArea"}, {"ARCSLN", "ArchipelagicSeaLaneArea"}, {"ASLXIS", "ArchipelagicSeaLaneAxis"},
    {"BRIDGE", "Bridge"},
    {"CANALS", "Canal"}, {"CAUSWY", "Causeway"}, {"CBLARE", "CableArea"},
    {"CBLOHD", "CableOverhead"}, {"CBLSUB", "CableSubmarine"},
    {"COALNE", "Coastline"}, {"CONVYR", "Conveyor"}, {"CONZNE", "ContiguousZone"},
    {"COSARE", "ContinentalShelfArea"}, {"CUSZNE", "CustomZone"}, {"DAMCON", "Dam"},
    {"DEPCNT", "DepthContour"}, {"DEPARE", "DepthArea"}, {"DOCARE", "DockArea"},
    {"DRGARE", "DredgedArea"}, {"DRYDOC", "DryDock"}, {"DWRTCL", "DeepWaterRouteCentreline"},
    {"DWRTPT", "DeepWaterRoutePart"},
    {"DYKCON", "Dyke"},
    {"EXEZNE", "ExclusiveEconomicZone"}, {"FAIRWY", "Fairway"}, {"FERYRT", "FerryRoute"},
    {"FLODOC", "FloatingDock"}, {"FNCLNE", "FenceWall"}, {"FSHGRD", "FishingGround"},
    {"FSHZNE", "FisheryZone"}, {"HRBARE", "HarbourAreaAdministrative"}, {"ICEARE", "IceArea"},
    {"ISTZNE", "InshoreTrafficZone"}, {"LAKARE", "Lake"}, {"LOKBSN", "LockBasin"},
    {"M_QUAL", "QualityOfBathymetricData"},
    {"NAVLNE", "NavigationLine"}, {"OILBAR", "OilBarrier"},
    {"OSPARE", "OffshoreProductionArea"}, {"PIPARE", "SubmarinePipelineArea"},
    {"PIPOHD", "PipelineOverhead"}, {"PIPSOL", "PipelineSubmarineOnLand"},
    {"PONTON", "Pontoon"},
    {"RADLNE", "RadarLine"}, {"RADRNG", "RadarRange"}, {"RAILWY", "Railway"},
    {"RCRTCL", "RecommendedRouteCentreline"}, {"RECTRC", "RecommendedTrack"}, {"RIVERS", "River"}, {"ROADWY", "Road"},
    {"RUNWAY", "Runway"}, {"SLOTOP", "SlopeTopline"}, {"STSLNE", "StraightTerritorialSeaBaseline"},
    {"TESARE", "TerritorialSeaArea"},
    {"TSEZNE", "SeparationZoneOrLine"}, {"TSSBND", "TrafficSeparationSchemeBoundary"},
    {"TSSCRS", "TrafficSeparationSchemeCrossing"},
    {"TSSLPT", "TrafficSeparationSchemeLanePart"}, {"TSSRON", "TrafficSeparationSchemeRoundabout"},
    {"TUNNEL", "Tunnel"}, {"TWRTPT", "TwoWayRoutePart"}, {"UNSARE", "UnsurveyedArea"},
};

constexpr Attribute attributes[]{
    {"BCNSHP", "beaconShape", ValueKind::integer}, {"BOYSHP", "buoyShape", ValueKind::integer},
    {"CATAIR", "categoryOfAirportAirfield", ValueKind::list}, {"CATACH", "categoryOfAnchorage", ValueKind::list},
    {"CATCAM", "categoryOfCardinalMark", ValueKind::integer}, {"CATCOA", "categoryOfCoastline", ValueKind::integer},
    {"CATCON", "categoryOfConveyor", ValueKind::integer}, {"CATCRN", "categoryOfCrane", ValueKind::integer},
    {"CATDOC", "categoryOfDock", ValueKind::integer},
    {"CATDAM", "categoryOfDam", ValueKind::integer}, {"CATDIS", "categoryOfDistanceMark", ValueKind::integer},
    {"CATDPG", "categoryOfDumpingGround", ValueKind::list}, {"CATFIF", "categoryOfFishingFacility", ValueKind::integer},
    {"CATFOG", "categoryOfFogSignal", ValueKind::integer}, {"CATGAT", "categoryOfGate", ValueKind::integer},
    {"CATHAF", "categoryOfHarbourFacility", ValueKind::list},
    {"CATLAM", "categoryOfLateralMark", ValueKind::integer}, {"CATLIT", "categoryOfLight", ValueKind::list},
    {"CATLMK", "categoryOfLandmark", ValueKind::list}, {"CATLND", "categoryOfLandRegion", ValueKind::list},
    {"CATMFA", "categoryOfMarineFarm", ValueKind::integer}, {"CATOBS", "categoryOfObstruction", ValueKind::integer},
    {"CATOFP", "categoryOfOffshorePlatform", ValueKind::list},
    {"CATPIL", "categoryOfPilotBoardingPlace", ValueKind::integer}, {"CATPLE", "categoryOfPile", ValueKind::integer},
    {"CATPRA", "categoryOfProductionArea", ValueKind::integer}, {"CATRAS", "categoryOfRadarStation", ValueKind::integer},
    {"CATROS", "categoryOfRadioStation", ValueKind::list}, {"CATRSC", "categoryOfRescueStation", ValueKind::list},
    {"CATSIL", "categoryOfSiloTank", ValueKind::integer}, {"CATSLC", "categoryOfShorelineConstruction", ValueKind::integer},
    {"CATSLO", "categoryOfSlope", ValueKind::integer}, {"CATSPM", "categoryOfSpecialPurposeMark", ValueKind::list},
    {"CATVEG", "categoryOfVegetation", ValueKind::list}, {"CATWRK", "categoryOfWreck", ValueKind::integer},
    {"CAT_TS", "categoryOfTidalStream", ValueKind::integer},
    {"COLOUR", "colour", ValueKind::list}, {"COLPAT", "colourPattern", ValueKind::list},
    {"COMCHA", "communicationChannel", ValueKind::text_list}, {"CONDTN", "condition", ValueKind::integer},
    {"CONRAD", "radarConspicuous", ValueKind::radar_conspicuous},
    {"CONVIS", "visualProminence", ValueKind::integer},
    {"DRVAL1", "depthRangeMinimumValue", ValueKind::scaled},
    {"DRVAL2", "depthRangeMaximumValue", ValueKind::scaled}, {"ELEVAT", "elevation", ValueKind::scaled},
    {"EXPSOU", "expositionOfSounding", ValueKind::integer}, {"FUNCTN", "function", ValueKind::list},
    {"HEIGHT", "height", ValueKind::scaled}, {"MARSYS", "marksNavigationalSystemOf", ValueKind::integer},
    {"NATCON", "natureOfConstruction", ValueKind::list}, {"NATQUA", "natureOfSurfaceQualifyingTerms", ValueKind::list},
    {"NATSUR", "natureOfSurface", ValueKind::list}, {"ORIENT", "orientationValue", ValueKind::scaled},
    {"PRODCT", "product", ValueKind::list}, {"QUASOU", "qualityOfVerticalMeasurement", ValueKind::list},
    {"RESTRN", "restriction", ValueKind::list}, {"SIGGEN", "signalGeneration", ValueKind::list},
    {"STATUS", "status", ValueKind::list}, {"SURROUNDING_DEPTH", "surroundingDepth", ValueKind::scaled},
    {"TECSOU", "techniqueOfVerticalMeasurement", ValueKind::list}, {"TOPSHP", "topmarkDaymarkShape", ValueKind::integer},
    {"TRAFIC", "trafficFlow", ValueKind::integer},
    {"VALACM", "valueOfAnnualChangeInMagneticVariation", ValueKind::scaled},
    {"VALMAG", "valueOfMagneticVariation", ValueKind::scaled},
    {"VALNMR", "valueOfNominalRange", ValueKind::scaled},
    {"VALDCO", "valueOfDepthContour", ValueKind::scaled}, {"VALSOU", "valueOfSounding", ValueKind::scaled},
    {"WATLEV", "waterLevelEffect", ValueKind::integer}, {"LITVIS", "lightVisibility", ValueKind::list},
    {"CATCBL", "categoryOfCable", ValueKind::integer}, {"CATPIP", "categoryOfPipelinePipe", ValueKind::list},
    {"CATROD", "categoryOfRoad", ValueKind::integer}, {"CATFRY", "categoryOfFerry", ValueKind::list},
    {"SCAMIN", "scaleMinimum", ValueKind::integer},
};

constexpr std::string_view host = R"(
PrimitiveType = {None = 0, Point = 1, Curve = 2, Surface = 3, MultiPoint = 4}
scaminInfinite = 2147483647
sqParams = {'SpatialAssociation', 'theQualityInformation', 'SpatialQuality'}
unpack = table.unpack
EqMetaMethodGuarantee = false
EncodeDEFString = function(text) return text end
local function noop() end
Debug = {StartPerformance = noop, StopPerformance = noop, FirstChanceError = noop, Trace = noop}

local emptyIterator = function() return nil end
local function spatialAssociation(feature)
    return {GetInformationAssociation = function() return feature._spatialQuality end}
end
local pointMethods = {
    GetFlattenedSpatialAssociations = function(feature)
        local association
        if feature._colocatedLight then
            association = {AssociatedFeatures = {{Code = feature._colocatedLight}}}
        elseif feature.PrimitiveType == PrimitiveType.Curve or
            (feature.PrimitiveType == PrimitiveType.Surface and
                (feature.Code == 'ShorelineConstruction' or feature.Code == 'Wreck')) then
            association = spatialAssociation(feature)
        else
            return emptyIterator
        end
        return function()
            local result = association
            association = nil
            return result
        end
    end,
    GetSpatialAssociation = spatialAssociation,
    GetSpatialAssociations = function() return {} end,
    FlattenSpatialAssociation = function() return {} end,
    GetFeatureAssociations = function() return {} end,
    GetInformationAssociations = function() return {} end,
    GetFeatureAssociation = emptyIterator,
    GetInformationAssociation = emptyIterator,
}
function GetFeatureName(feature)
    feature._nameRead = true
    local primary = feature.featureName[1]
    return primary and primary.name or nil
end

function ChartViewerRun(rule, feature, context, colocatedText, dateHighlight)
    setmetatable(feature, {__index = function(self, key)
        if type(key) == 'string' and key:sub(1, 1) == '!' then return rawget(self, key:sub(2)) end
        return pointMethods[key]
    end})
    local output = {}
    local portrayal = {
        DrawingInstructions = output,
        AddInstructions = function(_, value) output[#output + 1] = value end,
        AddTextInstruction = function(self, text, textGroup, textPriority, featureGroup, priority, lightDescription)
            if feature.Code == 'SeabedArea' and textGroup == 25 then
                text = feature._seabedLabel or text
            end
            if text and #text > 0 then
                local caption, depths = text:gsub('\1', '')
                output[#output + 1] = {caption, textPriority or 23, lightDescription or false, depths > 0}
            end
        end,
        GetColocatedTextCount = function() return colocatedText end,
        GetInstructionCount = function() return #output end,
        AddSpatialReference = function() end,
        SimpleLineStyle = function(_, style, width, color)
            output[#output + 1] = 'SimpleLineStyle:' .. style .. ',' .. width .. ',' .. color
        end,
    }
    local viewingGroup = rule(feature, portrayal, context)
    if feature.Code == 'SeabedArea' and feature._hardBottom then
        portrayal:AddInstructions('FontSize:10;FontColor:CHBLK;TextAlignHorizontal:Center;TextAlignVertical:Center')
        portrayal:AddTextInstruction('h', 25, 24, viewingGroup)
    end
    if context.PaperAnnotations and feature.Code == 'PilotBoardingPlace' and feature.categoryOfPilotBoardingPlace == 2 then
        -- INT 1 T1.4 uses an H beside the paper pilot boarding symbol.
        local offset = feature.PrimitiveType == PrimitiveType.Surface and '7.02' or '3.51'
        portrayal:AddInstructions('LocalOffset:' .. offset .. ',-3.51;TextAlignHorizontal:Start;TextAlignVertical:Center;FontSize:10;FontColor:CHMGD')
        portrayal:AddTextInstruction('H', 21, 24, viewingGroup)
    end
    if context.ChartOne and viewingGroup then
        if not feature._nameRead then
            local name = GetFeatureName(feature)
            local dredged = feature.Code == 'DredgedArea'
            if name and not (dredged and string.lower(name) == 'dredged area') then
                local offset = dredged and '-7.02' or '-3.51'
                portrayal:AddInstructions('TextAlignHorizontal:Center;TextAlignVertical:Top;LocalOffset:0,' .. offset .. ';FontColor:CHBLK')
                portrayal:AddTextInstruction(name)
            end
        end
        ProcessNauticalInformation(feature, portrayal, context, viewingGroup)
        if dateHighlight then AddDateDependentSymbol(feature, portrayal, context, viewingGroup) end
    end
    return output
end

local chartDepthFields = {'depthRangeMinimumValue', 'depthRangeMaximumValue', 'valueOfDepthContour',
                          'valueOfSounding', 'defaultClearanceDepth'}

function ChartViewerRunWithDepth(rule, feature, context, colocatedText, dateHighlight, factor, suffix)
    local depthFields
    for _, field in ipairs(chartDepthFields) do
        local value = feature[field]
        if type(value) == 'table' then
            depthFields = depthFields or {}
            depthFields[value] = true
        end
    end
    if not depthFields and feature.Code ~= 'DepthContour' then
        return ChartViewerRun(rule, feature, context, colocatedText, dateHighlight), false
    end
    -- The catalogue's comparisons use metric attributes. Convert only when a
    -- rule asks its sounding, contour, or depth-caption formatter to draw a value.
    local sounding, contour, encode = SNDFRM04, SAFCON01, EncodeString
    local usedDepth = false
    local function converted(depth)
        return CreateScaledDecimal(math.floor(depth:ToNumber() * factor * 1000 + 0.5), 3)
    end
    SNDFRM04 = function(object, portrayal, parameters, point, depth)
        usedDepth = true
        if factor ~= 1 then
            local shallow = depth <= parameters.SafetyDepth
            depth = converted(depth)
            local limit = shallow and depth or CreateScaledDecimal(depth.Value - 1, depth.Scale)
            parameters = setmetatable({SafetyDepth = limit}, {__index = parameters})
        end
        return sounding(object, portrayal, parameters, point, depth)
    end
    if contour then
        SAFCON01 = function(parameters, depth)
            usedDepth = true
            return contour(parameters, factor == 1 and depth or converted(depth))
        end
    end
    EncodeString = function(value, format)
        if not depthFields or not depthFields[value] then return encode(value, format) end
        usedDepth = true
        if factor ~= 1 then
            if format and format:sub(-1) == 'm' then format = format:sub(1, -2) end
            local depth = math.floor(value:ToNumber() * factor * 10 + 0.5) / 10
            -- The marker survives concatenation with a dredged date and is
            -- stripped when the rule emits the completed caption.
            return '\1' .. encode(depth, format) .. suffix
        end
        return '\1' .. encode(value, format)
    end
    local ok, output = pcall(ChartViewerRun, rule, feature, context, colocatedText, dateHighlight)
    SNDFRM04, SAFCON01, EncodeString = sounding, contour, encode
    if not ok then error(output) end
    return output, usedDepth
end

function ChartViewerSounding(depth, scale, context, quality, technique, status, horizontal, shallow)
    local sounding = setmetatable({Code = contains(quality, {5}) and 'DepthNoBottomFound' or 'Sounding',
        qualityOfVerticalMeasurement = quality, techniqueOfVerticalMeasurement = technique, status = status},
        {__index = pointMethods})
    local spatial
    if horizontal then
        sounding._spatialQuality = {qualityOfHorizontalMeasurement = horizontal}
        spatial = spatialAssociation(sounding)
    end
    -- Keep the safety class of the source depth when the displayed number is converted.
    if shallow ~= nil then
        local limit = CreateScaledDecimal(shallow and depth or depth - 1, scale)
        context = setmetatable({SafetyDepth = limit}, {__index = context})
    end
    return SNDFRM04(sounding, nil, context, spatial, CreateScaledDecimal(depth, scale))
end

function ChartViewerSector(feature, first, last, orientation)
    local sector = {colour = feature.colour, valueOfNominalRange = feature.valueOfNominalRange,
        lightVisibility = feature.lightVisibility}
    if first and last then
        sector.sectorLimit = {
            sectorLimitOne = {sectorBearing = CreateScaledDecimal(first, 3)},
            sectorLimitTwo = {sectorBearing = CreateScaledDecimal(last, 3)},
        }
    elseif orientation then
        sector.directionalCharacter = {
            moireEffect = contains(feature.categoryOfLight, {16}),
            orientation = {orientationValue = CreateScaledDecimal(orientation, 3)}
        }
    end
    feature.rhythmOfLight.lightSector = {sector}
    feature.sectorCharacteristics = {feature.rhythmOfLight}
end

function ChartViewerAppendSector(feature, member)
    local addition = member.sectorCharacteristics[1]
    local period = addition.signalPeriod and addition.signalPeriod:ToNumber()
    for _, rhythm in ipairs(feature.sectorCharacteristics) do
        if rhythm.lightCharacteristic == addition.lightCharacteristic and
           (rhythm.signalPeriod and rhythm.signalPeriod:ToNumber()) == period and
           rhythm.signalGroup[1] == addition.signalGroup[1] and rhythm._sequence == addition._sequence then
            table.insert(rhythm.lightSector, addition.lightSector[1])
            return
        end
    end
    table.insert(feature.sectorCharacteristics, addition)
end
)";

std::string_view get(const EncPoint& point, std::string_view acronym) {
    const auto field = std::ranges::find(point.attributes, acronym,
                                         &std::pair<std::string, std::string>::first);
    return field == point.attributes.end() ? std::string_view{} : std::string_view(field->second);
}

std::string_view trimmed(std::string_view value) {
    const auto first = value.find_first_not_of(" \r\n\t");
    if (first == std::string_view::npos) {
        return {};
    }
    return value.substr(first, value.find_last_not_of(" \r\n\t") - first + 1U);
}

template <typename T>
std::optional<T> number(std::string_view input) {
    input = trimmed(input);
    if (input.empty()) {
        return std::nullopt;
    }
    T value{};
    const auto end = input.data() + input.size();
    const auto result = std::from_chars(input.data(), end, value);
    if (result.ec != std::errc{} || result.ptr != end || !std::isfinite(value)) {
        return std::nullopt;
    }
    return value;
}

std::string_view unwrapped_list(std::string_view input) {
    // GDAL formats list fields as "(length:a,b,c)" unless LIST_AS_STRING is enabled.
    if (input.starts_with('(') && input.ends_with(')')) {
        const auto colon = input.find(':');
        if (colon == std::string_view::npos) {
            return {};
        }
        input = input.substr(colon + 1, input.size() - colon - 2);
    }
    return input.size() <= 1024 ? input : std::string_view{};
}

std::vector<int> integer_list(std::string_view input) {
    input = unwrapped_list(input);
    std::vector<int> values;
    while (!input.empty()) {
        const auto delimiter = input.find(',');
        if (const auto parsed = number<int>(input.substr(0, delimiter))) {
            values.push_back(*parsed);
        }
        if (delimiter == std::string_view::npos) {
            break;
        }
        input.remove_prefix(delimiter + 1);
    }
    return values;
}

std::vector<std::vector<int>> seabed_layers(std::string_view input) {
    input = unwrapped_list(input);
    if (input.empty()) return {};
    std::vector<std::vector<int>> layers(1);
    while (true) {
        const auto delimiter = input.find_first_of(",/");
        layers.back().push_back(number<int>(input.substr(0, delimiter)).value_or(0));
        if (delimiter == input.npos) break;
        if (input[delimiter] == '/') layers.emplace_back();
        input.remove_prefix(delimiter + 1);
    }
    return layers;
}

bool information_is(const EncPoint& point, std::string_view term) {
    const auto text = trimmed(get(point, "INFORM"));
    return text.size() == term.size() && g_ascii_strncasecmp(text.data(), term.data(), term.size()) == 0;
}

std::optional<int> virtual_aid_type(const EncPoint& point) {
    const auto class_name = trimmed(get(point, "CLSNAM"));
    const auto comma = class_name.find(',');
    const auto kind = trimmed(class_name.substr(0, comma));
    const auto equal = [](std::string_view lhs, std::string_view rhs) {
        return lhs.size() == rhs.size() && g_ascii_strncasecmp(lhs.data(), rhs.data(), rhs.size()) == 0;
    };
    if (!equal(kind, "Virtual AtoN") && !equal(kind, "Virtual AIS AtoN")) return std::nullopt;
    if (comma == class_name.npos) return 0;
    const auto category = trimmed(class_name.substr(comma + 1));
    // S-57 UOC Table 12.6 CLSNAM categories and S-101 DCEG §27.198 enumerations.
    constexpr std::array<std::pair<std::string_view, int>, 8> types{{
        {"North Cardinal", 1}, {"East Cardinal", 2}, {"South Cardinal", 3}, {"West Cardinal", 4},
        {"Isolated Danger", 9}, {"Safe Water", 10}, {"Special Purpose", 11}, {"Wreck Marking", 12},
    }};
    for (const auto& [name, value] : types) {
        if (equal(category, name)) return value;
    }
    const auto system = number<int>(get(point, "PORTRAYAL_BUOYAGE_SYSTEM"));
    if (system == 1 || system == 2) {
        const auto offset = system == 1 ? 0 : 2;
        if (equal(category, "Port Lateral")) return 5 + offset;
        if (equal(category, "Starboard Lateral")) return 6 + offset;
    }
    return 0;
}

bool morse_group(std::string_view group) {
    const auto letter = [](char c) { return c >= 'A' && c <= 'Z'; };
    return (!group.empty() && group.size() <= 4 && std::ranges::all_of(group, letter)) ||
           (group.size() == 2 && letter(group[0]) && group[1] >= '0' && group[1] <= '9');
}

std::string paper_fog_caption(const EncPoint& point) {
    constexpr std::array<std::string_view, 11> types{
        "", "GUN", "DIA", "SIREN", "HORN", "HORN", "HORN", "BELL", "WHIS", "GONG", "HORN",
    };
    const auto category = number<unsigned>(get(point, "CATFOG")).value_or(0);
    if (category == 0 || category >= types.size()) return {};
    std::string caption(types[category]);
    auto groups = trimmed(get(point, "SIGGRP"));
    while (!groups.empty()) {
        const bool bracketed = groups.starts_with('(');
        const auto end = bracketed ? groups.find(')') : groups.size();
        if (end == groups.npos) break;
        const auto group = bracketed ? groups.substr(1, end - 1) : groups;
        const auto digit = [](char c) { return c >= '0' && c <= '9'; };
        const bool count = !group.empty() && digit(group.front()) && digit(group.back()) &&
            group.find("++") == group.npos && std::ranges::all_of(group, [&](char c) { return digit(c) || c == '+'; });
        if (morse_group(group)) caption += " Mo(" + std::string(group) + ')';
        else if (count) caption += '(' + std::string(group) + ')';
        if (!bracketed) break;
        groups.remove_prefix(end + 1);
    }
    const auto append = [&](std::string_view key, const char* unit) {
        if (const auto value = number<double>(get(point, key)); value && *value > 0) {
            char buffer[32];
            if (const auto [end, error] = std::to_chars(buffer, buffer + sizeof(buffer), *value);
                error == std::errc{}) {
                caption += ' ';
                caption.append(buffer, end);
                caption += unit;
            }
        }
    };
    append("SIGPER", "s");
    append("VALMXR", "M");
    const auto generation = integer_list(get(point, "SIGGEN"));
    if (std::ranges::any_of(generation, [](auto code) { return code == 3 || code == 5 || code == 6; })) {
        caption += " (man)";
    }
    return caption;
}

std::string paper_racon_caption(const EncPoint& point) {
    const auto category = number<int>(get(point, "CATRTB"));
    if (category != 2 && category != 3) return {};
    auto group = trimmed(get(point, "SIGGRP"));
    if (group.size() >= 2 && group.starts_with('(') && group.ends_with(')')) {
        group = group.substr(1, group.size() - 2);
    }
    // IHO S-4 B-486.3 includes the identification with the paper legend.
    return morse_group(group) ? "RACON (" + std::string(group) + ')' : "RACON";
}

int vertical_technique(int s57_value) {
    // S-65 Annex B, technique of sounding measurement.
    switch (s57_value) {
        case 6: return 18; // mechanically swept
        case 7: return 15; // LIDAR
        case 14: return 17; // hyperspectral imagery
        default: return s57_value;
    }
}

bool bridge_opens(const EncPoint& feature) {
    const auto categories = integer_list(get(feature, "CATBRG"));
    return std::ranges::any_of(categories, [](int category) {
        return category == 2 || category == 3 || category == 4 || category == 5 || category == 7;
    });
}

const char* feature_code(const EncPoint& point, int primitive = 0) {
    if (!point.s101_type.empty()) return point.s101_type.c_str();
    const auto mode = [&point](std::string_view key) { return number<int>(get(point, key)).value_or(0); };
    const auto source_primitive = primitive == 0 ? number<int>(get(point, "PRIM")).value_or(1) : primitive;
    if (point.acronym == "BOYSPP") {
        // S-65 Annex B §12.4.1.1 identifies the blue-and-yellow, vertically striped wreck mark.
        const auto shape = mode("BOYSHP");
        const auto categories = integer_list(get(point, "CATSPM"));
        const auto colors = integer_list(get(point, "COLOUR"));
        const auto pattern = integer_list(get(point, "COLPAT"));
        const bool wreck_colors = colors.size() == 2 &&
            std::ranges::find(colors, 5) != colors.end() && std::ranges::find(colors, 6) != colors.end();
        if (shape >= 1 && shape <= 6 && wreck_colors &&
            std::ranges::equal(categories, std::array{27}) && std::ranges::equal(pattern, std::array{2})) {
            return "EmergencyWreckMarkingBuoy";
        }
    }
    if (point.acronym == "SMCFAC" && source_primitive == 1) {
        const auto categories = integer_list(get(point, "CATSCF"));
        if (std::ranges::find(categories, 29) != categories.end()) {
            return "MooringBuoy";
        }
    }
    if (point.acronym == "MORFAC") {
        switch (mode("CATMOR")) {
            case 1:
            case 2: return "Dolphin";
            case 3: return "Bollard";
            case 4: return "ShorelineConstruction";
            case 5: return "Pile";
            case 7: return "MooringBuoy";
            default: return nullptr;
        }
    }
    if (point.acronym == "LIGHTS") {
        const auto categories = integer_list(get(point, "CATLIT"));
        if (std::ranges::find(categories, 6) != categories.end()) {
            return "LightAirObstruction";
        }
        if (std::ranges::find(categories, 7) != categories.end()) {
            return "LightFogDetector";
        }
        if ((!get(point, "SECTR1").empty() && !get(point, "SECTR2").empty()) ||
            std::ranges::find(categories, 1) != categories.end() ||
            std::ranges::find(categories, 16) != categories.end()) {
            return "LightSectored";
        }
        return "LightAllAround";
    }
    if (point.acronym == "LNDMRK") {
        const auto categories = integer_list(get(point, "CATLMK"));
        return std::ranges::find(categories, 19) != categories.end() ? "WindTurbine" : "Landmark";
    }
    if (point.acronym == "OBSTRN") {
        // S-65 Annex B §6.2.2 uses these explicit conventions for legacy obstructions.
        if (mode("CATOBS") == 7 && (source_primitive == 1 || source_primitive == 3)) {
            return "FoulGround";
        }
        if ((source_primitive == 2 || source_primitive == 3) && information_is(point, "Submerged weir")) {
            return "Dam";
        }
    }
    if (point.acronym == "CTNARE" && (source_primitive == 1 || source_primitive == 3) &&
        information_is(point, "Discoloured water")) {
        // S-65 Annex B §6.5 reserves the discoloured-water rule for this encoded information.
        return "DiscolouredWater";
    }
    if (point.acronym == "WEDKLP" && mode("CATWED") == 3) {
        return "Seagrass";
    }
    if (point.acronym == "CTRPNT") {
        return (mode("CATCTR") == 1 || mode("CATCTR") == 5) ? "Landmark" : nullptr;
    }
    if (point.acronym == "BRIDGE" || point.acronym == "DAMCON") {
        return "Landmark";
    }
    if (point.acronym == "RUNWAY") {
        return mode("CATRUN") == 2 ? "Helipad" : nullptr;
    }
    if (point.acronym == "TOPMAR") {
        return "Daymark";
    }
    if (point.acronym == "RESARE") {
        const auto categories = integer_list(get(point, "CATREA"));
        // S-65 Annex B assigns dredging areas to offshore production instead.
        return std::ranges::find(categories, 21) == categories.end() ? "RestrictedArea" : nullptr;
    }
    const auto match = std::ranges::find(feature_codes, point.acronym,
                                         &std::pair<std::string_view, const char*>::first);
    return match == std::ranges::end(feature_codes) ? nullptr : match->second;
}

std::string lua_error_text(lua_State* state) {
    const auto* error = lua_tostring(state, -1);
    return error ? error : "Lua returned a non-text error";
}

class LuaStack {
public:
    explicit LuaStack(lua_State* value) : state(value), top(lua_gettop(state)) {}
    ~LuaStack() { lua_settop(state, top); }
    LuaStack(const LuaStack&) = delete;
    LuaStack& operator=(const LuaStack&) = delete;

private:
    lua_State* state;
    int top;
};

void call(lua_State* state, int arguments, int results) {
    if (lua_pcall(state, arguments, results, 0) != LUA_OK) {
        throw std::runtime_error(lua_error_text(state));
    }
}

void load_script(lua_State* state, std::string_view buffer, const char* name) {
    if (luaL_loadbufferx(state, buffer.data(), buffer.size(), name, "t") != LUA_OK) {
        throw std::runtime_error(lua_error_text(state));
    }
}

using LuaState = std::unique_ptr<lua_State, decltype(&lua_close)>;

LuaState new_lua_state() {
    LuaState state(luaL_newstate(), &lua_close);
    if (!state) {
        throw std::runtime_error("Cannot initialize Lua portrayal");
    }
    return state;
}

int append_bytecode(lua_State*, const void* data, std::size_t size, void* output) {
    static_cast<std::string*>(output)->append(static_cast<const char*>(data), size);
    return 0;
}

std::string compile_rule(lua_State* state, std::string_view source, const std::string& name) {
    const int top = lua_gettop(state);
    load_script(state, source, name.c_str());
    std::string bytecode;
    // Keep debug information so rule errors still name their file and line.
    const int status = lua_dump(state, append_bytecode, &bytecode, 0);
    lua_settop(state, top);
    if (status != 0 || bytecode.empty()) {
        throw std::runtime_error("Cannot compile IHO rule " + name);
    }
    return bytecode;
}

// Finds a rule module for require(): bytecode when this Lua library accepts it,
// otherwise the source. Modules compile only when a feature first needs them.
int catalogue_searcher(lua_State* state) {
    const auto* catalogue = static_cast<const PreparedCatalogue*>(lua_touserdata(state, lua_upvalueindex(1)));
    std::size_t size = 0;
    const char* requested = luaL_checklstring(state, 1, &size);
    const std::string name(requested, size);
    if (const auto code = catalogue->bytecode.find(name); code != catalogue->bytecode.end() &&
        luaL_loadbufferx(state, code->second.data(), code->second.size(), name.c_str(), "b") == LUA_OK) {
        lua_pushvalue(state, 1);
        return 2;
    }
    lua_settop(state, 1);
    if (const auto source = catalogue->rules.find(name); source != catalogue->rules.end()) {
        if (luaL_loadbufferx(state, source->second.data(), source->second.size(), name.c_str(), "t") != LUA_OK) {
            return lua_error(state);
        }
        lua_pushvalue(state, 1);
        return 2;
    }
    lua_pushfstring(state, "\n\tno IHO catalogue rule '%s'", requested);
    return 1;
}

void push_scaled(lua_State* state, double value, int digits = 3) {
    if (!std::isfinite(value) || std::abs(value) > 1.0e8) {
        lua_pushnil(state);
        return;
    }
    constexpr int factors[]{1, 10, 100, 1000};
    lua_getglobal(state, "CreateScaledDecimal");
    lua_pushinteger(state, std::llround(value * factors[digits]));
    lua_pushinteger(state, digits);
    call(state, 2, 1);
}

void set_number(lua_State* state, int feature, const char* name, int value) {
    lua_pushinteger(state, value);
    lua_setfield(state, feature, name);
}

void set_list(lua_State* state, int feature, const char* name, const std::vector<int>& values) {
    lua_createtable(state, static_cast<int>(values.size()), 0);
    int index = 1;
    for (auto value : values) {
        lua_pushinteger(state, value);
        lua_seti(state, -2, index++);
    }
    lua_setfield(state, feature, name);
}

void push_list_mask(lua_State* state, std::uint32_t mask) {
    lua_createtable(state, std::popcount(mask), 0);
    int index = 1;
    while (mask) {
        lua_pushinteger(state, std::countr_zero(mask));
        lua_seti(state, -2, index++);
        mask &= mask - 1;
    }
}

void scale_field(lua_State* state, int feature, const char* name, double value) {
    push_scaled(state, value);
    lua_setfield(state, feature, name);
}

void push_vertical_clearance(lua_State* state, const EncPoint& point, std::string_view source) {
    lua_createtable(state, 0, 3);
    const auto clearance = lua_absindex(state, -1);
    if (const auto value = number<double>(get(point, source))) {
        scale_field(state, clearance, "verticalClearanceValue", *value);
    }
    if (const auto uncertainty = number<double>(get(point, "VERACC"))) {
        lua_createtable(state, 0, 1);
        scale_field(state, lua_absindex(state, -1), "uncertaintyFixed", *uncertainty);
        lua_setfield(state, clearance, "verticalUncertainty");
    }
}

void set_text(lua_State* state, int feature, const char* name, std::string_view value) {
    if (!value.empty()) {
        lua_pushlstring(state, value.data(), value.size());
        lua_setfield(state, feature, name);
    }
}

std::string s100_date(std::string_view input) {
    if (input.size() == 8 && std::ranges::all_of(input, [](char character) {
            return character >= '0' && character <= '9';
        })) {
        return std::string(input.substr(0, 4)) + '-' + std::string(input.substr(4, 2)) + '-' +
               std::string(input.substr(6, 2));
    }
    return {};
}

void push_seabed_characteristics(lua_State* state, const EncPoint& point, int feature) {
    constexpr std::array<std::string_view, 19> natures{
        "", "M", "Cy", "Si", "S", "St", "G", "P", "Cb", "R", "", "R", "", "", "Co", "", "", "Sh", "R",
    };
    constexpr std::array<std::string_view, 11> qualifiers{
        "", "f", "m", "c", "bk", "sy", "so", "sf", "v", "ca", "h",
    };
    const auto nature = seabed_layers(get(point, "NATSUR"));
    const auto quality = seabed_layers(get(point, "NATQUA"));
    std::string label;
    lua_createtable(state, 4, 0);
    int index = 1;
    for (std::size_t layer = 0; layer < nature.size(); ++layer) {
        std::string layer_label;
        for (std::size_t part = 0; part < nature[layer].size(); ++part) {
            const auto kind = static_cast<std::size_t>(nature[layer][part]);
            if (kind >= natures.size() || natures[kind].empty()) continue;
            const auto qualifier = layer < quality.size() && part < quality[layer].size()
                ? static_cast<std::size_t>(quality[layer][part]) : 0;
            lua_createtable(state, 0, 3);
            const auto characteristics = lua_absindex(state, -1);
            set_number(state, characteristics, "natureOfSurface", static_cast<int>(kind));
            set_number(state, characteristics, "underlyingLayer", static_cast<int>(layer));
            if (!layer_label.empty()) layer_label += ' ';
            if (qualifier > 0 && qualifier < qualifiers.size()) {
                set_number(state, characteristics, "natureOfSurfaceQualifyingTerms", static_cast<int>(qualifier));
                layer_label += qualifiers[qualifier];
            }
            layer_label += natures[kind];
            lua_seti(state, -2, index++);
        }
        if (!layer_label.empty()) {
            if (!label.empty()) label += '/';
            label += layer_label;
        }
    }
    const bool hard_bottom = nature.empty() && quality.size() == 1 &&
        std::ranges::equal(quality.front(), std::array{10});
    if (hard_bottom) {
        lua_createtable(state, 0, 2);
        const auto characteristics = lua_absindex(state, -1);
        set_number(state, characteristics, "natureOfSurfaceQualifyingTerms", 10);
        set_number(state, characteristics, "underlyingLayer", 0);
        lua_seti(state, -2, index);
    }
    lua_setfield(state, feature, "surfaceCharacteristics");
    if (hard_bottom) {
        lua_pushboolean(state, true);
        lua_setfield(state, feature, "_hardBottom");
    }
    set_text(state, feature, "_seabedLabel", label);
}

void push_feature(lua_State* state, const EncPoint& point, const char* rule, std::optional<int> topmark,
                  int primitive) {
    lua_createtable(state, 0, 20);
    const auto feature = lua_absindex(state, -1);
    lua_pushstring(state, rule);
    lua_setfield(state, feature, "Code");
    set_number(state, feature, "PrimitiveType", primitive);
    if (std::string_view(rule) == "VirtualAISAidToNavigation") {
        set_number(state, feature, "virtualAISAidToNavigationType", virtual_aid_type(point).value_or(0));
    }

    // Some mandatory list fields may be empty after an S-57 unknown attribute value.
    for (const char* name : {"colour", "status", "signalGeneration", "featureName",
                            "categoryOfAnchorage", "categoryOfSpecialPurposeMark", "categoryOfLight",
                            "categoryOfAirportAirfield", "restriction"}) {
        lua_newtable(state);
        lua_setfield(state, feature, name);
    }
    if (const auto quality = number<int>(get(point, "QUAPOS"))) {
        lua_createtable(state, 0, 1);
        set_number(state, lua_absindex(state, -1), "qualityOfHorizontalMeasurement", *quality);
        lua_setfield(state, feature, "_spatialQuality");
    }
    if (point.acronym == "M_QUAL") {
        // S-65 Annex B §2.2.3.1 preserves CATZOC as the basis of transitional portrayal.
        lua_createtable(state, 1, 0);
        lua_createtable(state, 0, 1);
        if (const auto category = number<int>(get(point, "CATZOC"));
            category && *category >= 1 && *category <= 6) {
            set_number(state, lua_absindex(state, -1), "categoryOfZoneOfConfidenceInData", *category);
        }
        lua_seti(state, -2, 1);
        lua_setfield(state, feature, "zoneOfConfidence");
    }
    for (const auto& [key, value] : point.attributes) {
        const auto attribute = std::ranges::find(attributes, key, &Attribute::source);
        if (attribute == std::ranges::end(attributes)) {
            continue;
        }
        switch (attribute->kind) {
            case ValueKind::integer:
                if (const auto parsed = number<int>(value)) {
                    set_number(state, feature, attribute->target, *parsed);
                }
                break;
            case ValueKind::list: {
                auto values = integer_list(value);
                if (key == "TECSOU") {
                    std::ranges::transform(values, values.begin(), vertical_technique);
                }
                set_list(state, feature, attribute->target, values);
                break;
            }
            case ValueKind::scaled:
                if (const auto parsed = number<double>(value)) {
                    scale_field(state, feature, attribute->target, *parsed);
                }
                break;
            case ValueKind::text_list:
                lua_createtable(state, 1, 0);
                if (!value.empty()) {
                    lua_pushlstring(state, value.data(), value.size());
                    lua_seti(state, -2, 1);
                }
                lua_setfield(state, feature, attribute->target);
                break;
            case ValueKind::radar_conspicuous:
                // S-65 §12.12 also treats a conspicuous radar reflector as true.
                if (const auto parsed = number<int>(value); parsed && *parsed >= 1 && *parsed <= 3) {
                    lua_pushboolean(state, *parsed != 2);
                    lua_setfield(state, feature, attribute->target);
                }
                break;
        }
    }
    if (point.acronym == "NAVLNE") {
        if (const auto category = number<int>(get(point, "CATNAV"))) {
            set_number(state, feature, "categoryOfNavigationLine", *category);
        }
        lua_createtable(state, 0, 1);
        if (const auto bearing = number<double>(get(point, "ORIENT"));
            bearing && *bearing >= 0.0 && *bearing <= 360.0) {
            scale_field(state, lua_absindex(state, -1), "orientationValue", *bearing);
        }
        lua_setfield(state, feature, "orientation");
    }
    if (point.acronym == "DISMAR") {
        // Inland distance marks carry the chainage in wtwdis. A legacy S-57
        // dictionary may omit its unit, so display the source number alone.
        if (const auto distance = number<double>(get(point, "wtwdis")); distance && std::isfinite(*distance)) {
            lua_createtable(state, 0, 1);
            lua_pushnumber(state, *distance);
            lua_setfield(state, -2, "waterwayDistance");
            lua_setfield(state, feature, "measuredDistanceValue");
        }
    }
    const auto name = get(point, "OBJNAM");
    if (!name.empty()) {
        lua_getfield(state, feature, "featureName");
        lua_createtable(state, 0, 1);
        lua_pushlstring(state, name.data(), name.size());
        lua_setfield(state, -2, "name");
        lua_seti(state, -2, 1);
        lua_pop(state, 1);
    }
    auto information = get(point, "INFORM");
    if (information.empty()) {
        information = get(point, "NINFOM");
    }
    const auto file = get(point, "TXTDSC");
    if (!information.empty() || !file.empty()) {
        lua_createtable(state, 1, 0);
        lua_createtable(state, 0, 2);
        const auto item = lua_absindex(state, -1);
        set_text(state, item, "text", information);
        set_text(state, item, "fileReference", file);
        lua_seti(state, -2, 1);
        lua_setfield(state, feature, "information");
    }
    const auto start_date = s100_date(get(point, "DATSTA"));
    const auto end_date = s100_date(get(point, "DATEND"));
    if (!start_date.empty() || !end_date.empty()) {
        lua_createtable(state, 0, 2);
        const auto item = lua_absindex(state, -1);
        set_text(state, item, "dateStart", start_date);
        set_text(state, item, "dateEnd", end_date);
        lua_setfield(state, feature, "fixedDateRange");
    }
    if (point.acronym == "WRECKS" && get(point, "VALSOU").empty() &&
        get(point, "HEIGHT").empty() && get(point, "WATLEV").empty()) {
        // Preserve the S-52 WRECKS05 clearance for a categorized wreck with
        // unknown water level and no surveyed sounding or height.
        const auto category = number<int>(get(point, "CATWRK"));
        if (category == 2) {
            scale_field(state, feature, "defaultClearanceDepth", -15.0);
        } else if (category == 1) {
            const auto seabed = number<double>(get(point, "SURROUNDING_DEPTH")).value_or(0.0);
            scale_field(state, feature, "defaultClearanceDepth", std::max(20.1, seabed - 66.0));
        }
    }
    if (point.acronym == "OBSTRN" && std::string_view(rule) == "Obstruction") {
        // These standardized S-57 INFORM values convert to S-101 category values.
        // Volcanoes are valid only as point features.
        if (primitive == 1 && information_is(point, "Active submarine volcano")) {
            set_number(state, feature, "categoryOfObstruction", 21);
        } else if (information_is(point, "Wave energy device")) {
            set_number(state, feature, "categoryOfObstruction", 12);
        } else if (information_is(point, "Underwater turbine")) {
            set_number(state, feature, "categoryOfObstruction", 20);
        } else if (information_is(point, "Decommissioned platform jacket")) {
            set_number(state, feature, "categoryOfObstruction", 24);
        }
    }
    if (point.acronym == "OBSTRN" && std::string_view(rule) == "Dam") {
        set_number(state, feature, "categoryOfDam", 1);
    }
    if (point.acronym == "CTRPNT") {
        const auto category = number<int>(get(point, "CATCTR"));
        set_list(state, feature, "categoryOfLandmark", {category == 1 ? 22 : 23});
        set_number(state, feature, "visualProminence", 2);
    }
    if (point.acronym == "RESARE") {
        auto categories = integer_list(get(point, "CATREA"));
        std::ranges::replace(categories, 26, 32);
        set_list(state, feature, "categoryOfRestrictedArea", categories);
        set_list(state, feature, "restriction", integer_list(get(point, "RESTRN")));
    }
    if (point.acronym == "OSPARE") {
        // S-65 Annex B §11.7.4 maps wind and tank farms from CATPRA.
        // S-57 can identify wave and current farms in a standardized INFORM value.
        const auto category = number<int>(get(point, "CATPRA"));
        if (category == 9) {
            set_number(state, feature, "categoryOfOffshoreProductionArea", 1);
        } else if (category == 8) {
            set_number(state, feature, "categoryOfOffshoreProductionArea", 4);
        } else if (information_is(point, "Wave farm")) {
            set_number(state, feature, "categoryOfOffshoreProductionArea", 2);
        } else if (information_is(point, "Current farm")) {
            set_number(state, feature, "categoryOfOffshoreProductionArea", 3);
        }
    }
    if (point.acronym == "RDOCAL") {
        // S-101 uses an orientation list that may be empty. An S-57 radio
        // calling-in feature carries at most one bearing.
        lua_createtable(state, 1, 0);
        if (const auto orientation = number<double>(get(point, "ORIENT"));
            orientation && *orientation >= 0 && *orientation <= 360) {
            push_scaled(state, *orientation);
            lua_seti(state, -2, 1);
        }
        lua_setfield(state, feature, "orientationValue");
    }
    if (point.acronym == "SMCFAC" && std::string_view(rule) == "MooringBuoy") {
        // S-65 Annex B §4.6.5 supplies a spherical shape for a converted visitors' mooring.
        set_number(state, feature, "buoyShape", 3);
        lua_pushboolean(state, true);
        lua_setfield(state, feature, "visitorsMooring");
    }
    if (point.acronym == "MORFAC") {
        const auto category = number<int>(get(point, "CATMOR"));
        if (category == 1 || category == 2) {
            set_number(state, feature, "categoryOfDolphin", *category);
        } else if (category == 4) {
            set_number(state, feature, "categoryOfShorelineConstruction", 23);
        } else if (category == 7 && get(point, "BOYSHP").empty()) {
            set_number(state, feature, "buoyShape", 3);
        }
    }
    if (const auto category = number<int>(get(point, "CATTRK"))) {
        lua_pushboolean(state, *category == 1);
        lua_setfield(state, feature, "basedOnFixedMarks");
    }
    const auto span_rule = std::string_view(rule);
    if (primitive == 1 && (point.acronym == "BRIDGE" || point.acronym == "DAMCON")) {
        // S-65 §§4.8.5 and 4.8.10 convert point dams and bridges to landmarks.
        set_list(state, feature, "categoryOfLandmark", {point.acronym == "BRIDGE" ? 26 : 27});
        if (get(point, "CONVIS").empty()) {
            set_number(state, feature, "visualProminence", 2);
        }
    } else if (point.acronym == "BRIDGE") {
        lua_pushboolean(state, bridge_opens(point));
        lua_setfield(state, feature, "openingBridge");
    }
    if (point.acronym == "TUNNEL" || point.acronym == "CONVYR" ||
        span_rule == "SpanFixed" || span_rule == "SpanOpening") {
        if (const auto horizontal_clearance = number<double>(get(point, "HORCLR"))) {
            lua_createtable(state, 0, 2);
            const auto clearance = lua_absindex(state, -1);
            scale_field(state, clearance, "horizontalClearanceValue", *horizontal_clearance);
            if (const auto uncertainty = number<double>(get(point, "HORACC"))) {
                scale_field(state, clearance, "horizontalDistanceUncertainty", *uncertainty);
            }
            lua_setfield(state, feature, "horizontalClearanceFixed");
        }
        if (span_rule == "SpanOpening") {
            push_vertical_clearance(state, point, "VERCCL");
            lua_setfield(state, feature, "verticalClearanceClosed");
            push_vertical_clearance(state, point, "VERCOP");
            const auto open_value = std::ranges::find(point.attributes, "VERCOP",
                                                         &std::pair<std::string, std::string>::first);
            lua_pushboolean(state, open_value == point.attributes.end());
            lua_setfield(state, -2, "verticalClearanceUnlimited");
            lua_setfield(state, feature, "verticalClearanceOpen");
        } else if (span_rule == "SpanFixed" || number<double>(get(point, "VERCLR"))) {
            push_vertical_clearance(state, point, "VERCLR");
            lua_setfield(state, feature, "verticalClearanceFixed");
        }
    } else if (point.acronym == "CBLOHD" || point.acronym == "PIPOHD") {
        if (number<double>(get(point, "VERCLR"))) {
            push_vertical_clearance(state, point, "VERCLR");
            lua_setfield(state, feature, "verticalClearanceFixed");
        }
        if (point.acronym == "CBLOHD" && number<double>(get(point, "VERCSA"))) {
            push_vertical_clearance(state, point, "VERCSA");
            lua_setfield(state, feature, "verticalClearanceSafe");
        }
    }
    if (topmark) {
        lua_createtable(state, 0, 1);
        lua_pushinteger(state, *topmark);
        lua_setfield(state, -2, "topmarkDaymarkShape");
        lua_setfield(state, feature, "topmark");
    }
    if (point.acronym == "TS_FEB" || point.acronym == "CURENT") {
        lua_createtable(state, 0, 1);
        if (const auto speed = number<double>(get(point, "CURVEL"))) {
            scale_field(state, lua_absindex(state, -1), "speedMaximum", *speed);
        }
        lua_setfield(state, feature, "speed");
    }
    if (point.acronym == "MAGVAR") {
        // S-101 encodes the S-57 reference year as a year-only truncated date.
        const auto year = trimmed(get(point, "RYRMGV"));
        if (year.size() == 4 && number<int>(year).value_or(0) > 0) {
            set_text(state, feature, "referenceYearForMagneticVariation", std::string(year) + "----");
        }
    }
    if (point.acronym == "LOCMAG") {
        // S-65 Annex B §3.1.2 converts VALLMA in decimal minutes to the
        // S-101 complex attribute in degrees. An absent value has no label.
        const auto value = number<double>(get(point, "VALLMA"));
        lua_createtable(state, value ? 1 : 0, 0);
        if (value) {
            lua_createtable(state, 0, 1);
            scale_field(state, lua_absindex(state, -1), "magneticAnomalyValue", *value / 60.0);
            lua_seti(state, -2, 1);
        }
        lua_setfield(state, feature, "valueOfLocalMagneticAnomaly");
    }
    if (point.acronym == "SBDARE") {
        push_seabed_characteristics(state, point, feature);
    }
    if (point.acronym == "LIGHTS") {
        const auto range = number<double>(get(point, "VALNMR"));
        lua_pushboolean(state, range && *range >= 10.0);
        lua_setfield(state, feature, "majorLight");
        lua_createtable(state, 0, 3);
        const auto rhythm = lua_absindex(state, -1);
        if (const auto characteristic = number<int>(get(point, "LITCHR"))) {
            set_number(state, rhythm, "lightCharacteristic", *characteristic);
        }
        if (const auto period = number<double>(get(point, "SIGPER"))) {
            scale_field(state, rhythm, "signalPeriod", *period);
        }
        lua_createtable(state, 1, 0);
        const auto signal_group = get(point, "SIGGRP");
        if (!signal_group.empty()) {
            lua_pushlstring(state, signal_group.data(), signal_group.size());
            lua_seti(state, -2, 1);
        }
        lua_setfield(state, rhythm, "signalGroup");
        set_text(state, rhythm, "_sequence", get(point, "SIGSEQ"));
        lua_setfield(state, feature, "rhythmOfLight");
        if (std::string_view(rule) == "LightSectored") {
            lua_getglobal(state, "ChartViewerSector");
            lua_pushvalue(state, feature);
            for (const auto attribute : {"SECTR1", "SECTR2", "ORIENT"}) {
                if (const auto value = number<double>(get(point, attribute)); value && *value >= 0.0 && *value <= 360.0) {
                    lua_pushinteger(state, std::llround(*value * 1000.0));
                } else {
                    lua_pushnil(state);
                }
            }
            call(state, 4, 0);
        }
    }
}

class Rules {
public:
    Rules(std::shared_ptr<const PreparedCatalogue> catalogue, const PortrayalSettings& settings)
        : catalogue_(std::move(catalogue)), state_(new_lua_state()) {
        auto* state = state_.get();
        luaL_openlibs(state);
        for (const auto library : {"io", "os", "debug", "dofile", "loadfile", "load"}) {
            lua_pushnil(state);
            lua_setglobal(state, library);
        }

        // Keep the preload searcher and replace the file and C searchers with
        // one that reads only the prepared catalogue.
        lua_getglobal(state, "package");
        lua_getfield(state, -1, "searchers");
        lua_pushlightuserdata(state, const_cast<PreparedCatalogue*>(catalogue_.get()));
        lua_pushcclosure(state, catalogue_searcher, 1);
        lua_seti(state, -2, 2);
        for (int i = 3; i <= 4; ++i) {
            lua_pushnil(state);
            lua_seti(state, -2, i);
        }
        lua_pop(state, 2);

        load_script(state, host, "ChartViewerHost");
        call(state, 0, 0);
        load_module("S100Scripting");
        load_module("SNDFRM04");
        configure(settings);
    }

    ~Rules() = default;
    Rules(const Rules&) = delete;
    Rules& operator=(const Rules&) = delete;

    [[nodiscard]] const PreparedCatalogue* catalogue() const { return catalogue_.get(); }

    // Give the state a fresh context for another cell or settings. The loaded
    // rule modules hold no per-feature state, so they are kept.
    void configure(const PortrayalSettings& settings) {
        auto* state = state_.get();
        safety_depth_ = settings.safety_depth;
        safety_contour_ = settings.safety_contour;
        deep_contour_ = settings.deep_contour;
        chart_one_ = settings.chart_one;
        date_range_ = settings.date_range;
        soundings_.clear();
        if (context_ != LUA_NOREF) {
            luaL_unref(state, LUA_REGISTRYINDEX, context_);
        }
        lua_createtable(state, 0, 11);
        const auto context = lua_absindex(state, -1);
        scale_field(state, context, "SafetyDepth", settings.safety_depth);
        scale_field(state, context, "SafetyContour", safety_contour_);
        scale_field(state, context, "ShallowContour", settings.shallow_contour);
        scale_field(state, context, "DeepContour", settings.deep_contour);
        scale_field(state, context, "SafetyHeight", 10.0);
        lua_pushboolean(state, settings.simplified_symbols);
        lua_setfield(state, context, "SimplifiedSymbols");
        lua_pushboolean(state, settings.plain_boundaries);
        lua_setfield(state, context, "PlainBoundaries");
        lua_pushboolean(state, settings.chart_one);
        lua_setfield(state, context, "ChartOne");
        lua_pushboolean(state, settings.show_contour_labels);
        lua_setfield(state, context, "ShowContourLabels");
        lua_pushboolean(state, !settings.two_shades);
        lua_setfield(state, context, "FourShades");
        lua_pushboolean(state, settings.shallow_water_dangers);
        lua_setfield(state, context, "ShallowWaterDangers");
        lua_pushboolean(state, settings.paper_annotations);
        lua_setfield(state, context, "PaperAnnotations");
        context_ = luaL_ref(state, LUA_REGISTRYINDEX);
    }

    void set_safety_contour(double depth) {
        if (depth == safety_contour_) {
            return;
        }
        auto* state = state_.get();
        const LuaStack frame(state);
        lua_rawgeti(state, LUA_REGISTRYINDEX, context_);
        const auto context = lua_absindex(state, -1);
        scale_field(state, context, "SafetyContour", depth);
        scale_field(state, context, "DeepContour", std::max(deep_contour_, depth));
        safety_contour_ = depth;
        soundings_.clear();
    }

    bool point(const EncPoint& point, const char* module, std::optional<int> topmark, int primitive,
               int colocated_text, auto emit, auto text, const char* colocated_light = nullptr,
               std::span<const EncPoint* const> additional_sectors = {},
               std::optional<SoundingUnit> depthUnit = {}) {
        auto* state = state_.get();
        const LuaStack frame(state);
        load_module(module);
        lua_getglobal(state, depthUnit ? "ChartViewerRunWithDepth" : "ChartViewerRun");
        if (lua_getglobal(state, module) != LUA_TFUNCTION) {
            throw std::runtime_error("IHO rule does not implement the expected point entry");
        }
        push_feature(state, point, module, topmark, primitive);
        const auto sector_feature = lua_absindex(state, -1);
        for (const auto* sector : additional_sectors) {
            lua_getglobal(state, "ChartViewerAppendSector");
            lua_pushvalue(state, sector_feature);
            push_feature(state, *sector, module, std::nullopt, primitive);
            call(state, 2, 0);
        }
        if (colocated_light) {
            lua_pushstring(state, colocated_light);
            lua_setfield(state, -2, "_colocatedLight");
        }
        lua_rawgeti(state, LUA_REGISTRYINDEX, context_);
        lua_pushinteger(state, colocated_text);
        const bool highlight_date = chart_one_ && date_portrayal({get(point, "DATSTA"), get(point, "DATEND"),
            get(point, "PERSTA"), get(point, "PEREND")}, date_range_).highlight;
        lua_pushboolean(state, highlight_date);
        bool usesDepth = false;
        if (depthUnit) {
            lua_pushnumber(state, displaySoundingDepth(1.0, *depthUnit));
            lua_pushstring(state, *depthUnit == SoundingUnit::feet ? " ft" :
                                  *depthUnit == SoundingUnit::fathoms ? " fathoms" : "");
            call(state, 7, 2);
            usesDepth = lua_toboolean(state, -1);
            lua_pop(state, 1);
        } else {
            call(state, 5, 1);
        }
        for (std::size_t index = 1; index <= lua_rawlen(state, -1); ++index) {
            lua_geti(state, -1, static_cast<lua_Integer>(index));
            std::size_t size = 0;
            if (lua_istable(state, -1)) {
                lua_geti(state, -1, 1);
                if (const auto* label = lua_tolstring(state, -1, &size)) {
                    lua_geti(state, -2, 2);
                    const int priority = static_cast<int>(lua_tointeger(state, -1));
                    lua_pop(state, 1);
                    lua_geti(state, -2, 3);
                    const bool light_description = lua_toboolean(state, -1) != 0;
                    lua_pop(state, 1);
                    lua_geti(state, -2, 4);
                    const bool depth = lua_toboolean(state, -1) != 0;
                    lua_pop(state, 1);
                    text(std::string_view(label, size), priority, light_description, depth);
                }
                lua_pop(state, 1);
            } else if (const auto* instruction = lua_tolstring(state, -1, &size)) {
                emit(std::string_view(instruction, size));
            }
            lua_pop(state, 1);
        }
        return usesDepth;
    }

    void sounding(const Sounding& sounding, SoundingUnit unit, auto emit) {
        const auto depth = displaySoundingDepth(sounding.depth, unit);
        if (!std::isfinite(depth) || std::abs(depth) >= 100'000.0F) {
            return;
        }
        std::uint32_t techniques{};
        for (auto raw = sounding.vertical_technique; raw; raw &= raw - 1) {
            techniques |= std::uint32_t{1} << vertical_technique(std::countr_zero(raw));
        }
        // The rule depends only on these values and the context, and a cell
        // repeats them many times, so each distinct sounding runs Lua once.
        // Millimetres hold every decimal an S-57 sounding factor encodes.
        // Alternate-unit keys retain the source sounding's metric safety class.
        const auto shallow = unit == SoundingUnit::metres ? std::nullopt : std::optional{
            std::llround(static_cast<double>(sounding.depth) * 1000.0) <= std::llround(safety_depth_ * 1000.0)};
        const SoundingKey key{std::llround(depth * 1000.0), sounding.vertical_quality,
                              techniques, sounding.status, sounding.horizontal_quality, shallow};
        auto found = soundings_.find(key);
        if (found == soundings_.end()) {
            found = soundings_.emplace(key, evaluate_sounding(key)).first;
        }
        for (const auto& symbol : found->second.symbols) {
            emit(symbol->c_str(), found->second.offset);
        }
    }

private:
    struct SoundingKey {
        long long depth; // Thousandths of the displayed unit.
        std::uint32_t quality;
        std::uint32_t techniques;
        std::uint32_t status;
        std::uint8_t horizontal;
        std::optional<bool> shallow;

        bool operator==(const SoundingKey&) const = default;
    };
    struct SoundingKeyHash {
        std::size_t operator()(const SoundingKey& key) const {
            auto hash = std::hash<long long>{}(key.depth);
            for (const auto value : {key.quality, key.techniques, key.status, std::uint32_t{key.horizontal}}) {
                hash = hash * 1'000'003U ^ value;
            }
            return hash * 3U + (key.shallow ? (*key.shallow ? 1U : 2U) : 0U);
        }
    };
    struct SoundingSymbols {
        std::vector<const std::string*> symbols;
        float offset{};
    };

    SoundingSymbols evaluate_sounding(const SoundingKey& key) {
        auto* state = state_.get();
        const LuaStack frame(state);
        // The rule formats the depth itself. Give it the source decimals, and
        // at least the tenths it shows.
        auto depth = key.depth;
        int scale = 3;
        while (scale > 1 && depth % 10 == 0) {
            depth /= 10;
            --scale;
        }
        lua_getglobal(state, "ChartViewerSounding");
        lua_pushinteger(state, depth);
        lua_pushinteger(state, scale);
        lua_rawgeti(state, LUA_REGISTRYINDEX, context_);
        push_list_mask(state, key.quality);
        push_list_mask(state, key.techniques);
        push_list_mask(state, key.status);
        if (key.horizontal) {
            lua_pushinteger(state, key.horizontal);
        } else {
            lua_pushnil(state);
        }
        if (key.shallow) {
            lua_pushboolean(state, *key.shallow);
        } else {
            lua_pushnil(state);
        }
        call(state, 8, 2);
        SoundingSymbols result;
        result.offset = static_cast<float>(lua_tonumber(state, -1));
        lua_pop(state, 1);
        for (std::size_t index = 1; index <= lua_rawlen(state, -1); ++index) {
            lua_geti(state, -1, static_cast<lua_Integer>(index));
            if (const auto* symbol = lua_tostring(state, -1)) {
                result.symbols.push_back(&*soundingGlyphs_.emplace(symbol).first);
            }
            lua_pop(state, 1);
        }
        return result;
    }

    void load_module(const std::string& name) {
        if (loaded_.contains(name)) {
            return;
        }
        auto* state = state_.get();
        lua_getglobal(state, "require");
        lua_pushlstring(state, name.data(), name.size());
        call(state, 1, 0);
        loaded_.insert(name);
    }

    std::shared_ptr<const PreparedCatalogue> catalogue_;
    LuaState state_;
    double safety_depth_{};
    double safety_contour_{};
    double deep_contour_{};
    bool chart_one_{};
    std::optional<PortrayalDateRange> date_range_;
    std::unordered_set<std::string> loaded_;
    int context_{LUA_NOREF};
    // References to set elements survive rehash. The rule state owns both caches.
    std::unordered_set<std::string> soundingGlyphs_;
    std::unordered_map<SoundingKey, SoundingSymbols, SoundingKeyHash> soundings_;
};

// Lua states outlive the cells they portray: each compile borrows a configured
// state and returns it, so rule modules load once per state, not once per cell.
class RulesPool {
public:
    struct Return {
        void operator()(Rules* rules) const { instance().release(std::unique_ptr<Rules>(rules)); }
    };
    using Lease = std::unique_ptr<Rules, Return>;

    static Lease acquire(const std::shared_ptr<const PreparedCatalogue>& catalogue,
                         const PortrayalSettings& settings) {
        auto& pool = instance();
        {
            const std::scoped_lock lock(pool.mutex_);
            const auto idle = std::ranges::find(pool.idle_, catalogue.get(), &Rules::catalogue);
            if (idle != pool.idle_.end()) {
                auto rules = std::move(*idle);
                pool.idle_.erase(idle);
                Lease lease(rules.release());
                lease->configure(settings);
                return lease;
            }
        }
        return Lease(new Rules(catalogue, settings));
    }

private:
    static RulesPool& instance() {
        // Never destroyed, so leases returned during exit stay valid.
        static auto* pool = new RulesPool;
        return *pool;
    }

    void release(std::unique_ptr<Rules> rules) {
        const std::scoped_lock lock(mutex_);
        const auto limit = std::max<std::size_t>(4, 2 * std::thread::hardware_concurrency());
        if (idle_.size() < limit) {
            idle_.push_back(std::move(rules));
        }
    }

    std::mutex mutex_;
    std::vector<std::unique_ptr<Rules>> idle_;
};

std::shared_ptr<const PreparedCatalogue> prepared_for(const PortrayalAtlas& atlas) {
    return atlas.prepared ? atlas.prepared : prepared_catalogue(atlas.catalogue);
}

constexpr float rad_per_degree = std::numbers::pi_v<float> / 180.0F;

constexpr std::uint32_t catalogueScaleInfinity = 2'147'483'647;

std::uint32_t visibilityDenominator(std::string_view value) {
    const auto scale = number<double>(value);
    return scale && *scale >= 1 && *scale < catalogueScaleInfinity && std::trunc(*scale) == *scale
        ? static_cast<std::uint32_t>(*scale) : 0U;
}

bool hasCategory(const EncPoint& point, std::string_view attribute, std::initializer_list<int> codes) {
    auto values = unwrapped_list(get(point, attribute));
    while (!values.empty()) {
        const auto delimiter = values.find(',');
        if (const auto value = number<int>(values.substr(0, delimiter));
            value && std::ranges::find(codes, *value) != codes.end()) return true;
        if (delimiter == std::string_view::npos) break;
        values.remove_prefix(delimiter + 1);
    }
    return false;
}

std::uint64_t stableIdentity(std::string_view name, std::string_view type, float x, float y, std::uint32_t record) {
    std::uint64_t hash = 14'695'981'039'346'656'037ULL;
    const auto byte = [&](std::uint8_t value) { hash = (hash ^ value) * 1'099'511'628'211ULL; };
    for (const auto value : type) byte(static_cast<std::uint8_t>(value));
    byte(0);
    if (!name.empty()) {
        for (const auto value : name) byte(static_cast<std::uint8_t>(value));
    } else {
        for (const auto word : {std::bit_cast<std::uint32_t>(x + 0.0F), std::bit_cast<std::uint32_t>(y + 0.0F), record}) {
            for (unsigned shift = 0; shift < 32; shift += 8) byte(static_cast<std::uint8_t>(word >> shift));
        }
    }
    return hash == 0 ? 1 : hash;
}

std::uint64_t pointIdentity(const EncPoint& point) {
    auto id = get(point, "PORTRAYAL_FEATURE_ID");
    if (id.empty() && point.acronym != "NEWOBJ") id = get(point, "LNAM");
    return stableIdentity(id,
                          point.acronym, point.x, point.y, point.source_record);
}

struct SemanticLimit {
    VisibilityClass type;
    float metresPerPixel;
    float compilationFactor{8};
};

double nominalRange(const EncPoint& point) {
    return number<double>(get(point, "VALNMR")).value_or(
        number<double>(get(point, "PORTRAYAL_NOMINAL_RANGE")).value_or(0));
}

SemanticLimit classify(const EncPoint& point, unsigned usageBand, bool inland) {
    using enum VisibilityClass;
    const auto placeClass = get(point, "ENC_PLACE_CLASS");
    const auto acronym = placeClass.empty() ? std::string_view{point.acronym} : placeClass;
    const bool offshore = !inland && usageBand >= 1 && usageBand <= 3;
    if (acronym == "LIGHTS") {
        const auto range = nominalRange(point);
        const auto characteristic = number<int>(get(point, "LITCHR")).value_or(0);
        if (hasCategory(point, "CATLIT", {5, 6, 7, 8, 9, 11}) || hasCategory(point, "STATUS", {4, 8, 11})) {
            return {localMark, 3};
        }
        if (hasCategory(point, "CATLIT", {1, 4, 12, 13, 14, 15, 16})) return {channelAid, inland ? 10.F : 20.F};
        if (offshore && range >= 20 && range <= 100 && characteristic != 12) return {landfall, 500, 32};
        if (!inland && range >= 10 && range <= 100) return {offshoreAid, 150, 20};
        if (!inland && (offshore || range >= 4)) return {channelAid, 10};
        return {localMark, 3};
    }
    if (acronym == "LITVES" || acronym == "LITFLT" || acronym == "RTPBCN") {
        return {offshoreAid, offshore ? 150.F : 25.F, 16};
    }
    if (acronym == "BOYISD" || acronym == "BOYSAW" || acronym == "BCNISD" || acronym == "BCNSAW") {
        return {offshoreAid, offshore ? (acronym.starts_with("BOY") ? 100.F : 50.F) : (inland ? 12.F : 25.F), 12};
    }
    if (acronym == "BOYCAR" || acronym == "BCNCAR") {
        const bool cardinal = hasCategory(point, "CATCAM", {1, 2, 3, 4});
        return {offshoreAid, inland ? 12.F : (offshore || cardinal ? 50.F : 25.F), 12};
    }
    if (acronym == "BOYLAT" || acronym == "BCNLAT") {
        const bool preferred = hasCategory(point, "CATLAM", {3, 4});
        const float limit = preferred || (usageBand > 0 && usageBand < 5) ? 20.F : 5.F;
        return {channelAid, inland ? std::max(8.F, limit) : limit};
    }
    if (acronym == "BOYSPP" || acronym == "BCNSPP") {
        const auto* type = feature_code(point);
        if ((type && std::string_view{type} == "EmergencyWreckMarkingBuoy") ||
            hasCategory(point, "CATSPM", {1, 15, 19, 27, 32, 45})) return {offshoreAid, offshore ? 50.F : 20.F};
        if (hasCategory(point, "CATSPM", {16, 41})) return {channelAid, 20};
        return {localMark, inland ? 5.F : 10.F};
    }
    if (acronym == "WRECKS" || acronym == "UWTROC" || acronym == "OBSTRN") {
        const auto depth = number<double>(get(point, "VALSOU"));
        const auto surrounding = number<double>(get(point, "SURROUNDING_DEPTH"));
        const bool doubtful = hasCategory(point, "QUASOU", {3, 4, 7, 8, 9}) || hasCategory(point, "STATUS", {18});
        const bool exposed = hasCategory(point, "WATLEV", {1, 2, 4, 5}) || hasCategory(point, "EXPSOU", {2});
        const bool significant = exposed || hasCategory(point, "CATWRK", {2, 4, 5}) ||
            hasCategory(point, "CATOBS", {9}) || (depth && *depth <= std::max(10.0, point.safety_contour)) ||
            (depth && surrounding && *surrounding - *depth >= 5);
        const bool knownNonDangerous = !significant && depth && !doubtful && hasCategory(point, "CATWRK", {1});
        if (knownNonDangerous) return {localMark, 20};
        return {hazard, offshore && significant ? 500.F : 100.F, 20};
    }
    if (acronym == "SEAARE" || acronym == "LNDRGN" || acronym == "LNDARE" || acronym == "LAKARE" ||
        acronym == "BUAARE") {
        if (usageBand > 0 && usageBand <= 2 && !inland) return {majorGeographic, 6'000, 48};
        return {geographic, acronym == "SEAARE" ? 600.F : 120.F, 24};
    }
    if (acronym == "HRBARE" || acronym == "HRBFAC" || acronym == "RIVERS" || acronym == "CANALS") {
        return {geographic, offshore ? 200.F : 35.F, 16};
    }
    if (acronym.starts_with("TSS") || acronym.starts_with("DWR") ||
        acronym == "RCTLPT" || acronym == "RECTRC" || acronym == "RCRTCL" || acronym == "NAVLNE" ||
        acronym == "TWRTPT" || acronym == "PRCARE" || acronym == "FAIRWY" || acronym == "PILBOP" ||
        acronym == "ACHARE") {
        return {routing, offshore ? 500.F : (inland ? 25.F : 60.F), 20};
    }
    if (acronym == "OFSPLF") return {offshoreAid, offshore ? 500.F : 80.F, 20};
    if (acronym == "LNDMRK" && hasCategory(point, "CATLMK", {17})) return {offshoreAid, offshore ? 150.F : 40.F, 20};
    if (acronym == "NOTMRK" || acronym == "DISMAR") return {notice, acronym == "NOTMRK" ? 3.F : 5.F};
    if (acronym == "MORFAC" || acronym == "BERTHS" || acronym == "ACHBRT") return {infrastructure, 1};
    if (acronym == "BRIDGE") return {infrastructure, inland ? 20.F : 10.F};
    if (acronym == "TOPMAR" || acronym == "DAYMAR" || acronym == "FOGSIG" || acronym == "RADRFL" ||
        acronym == "RETRFL" || acronym.starts_with("BCN") || acronym.starts_with("BOY")) {
        return {localMark, 5};
    }
    return {annotation, inland ? 5.F : 15.F};
}

float compilationLimit(float compilationScale, SemanticLimit limit, bool inland) {
    if (!(std::isfinite(compilationScale) && compilationScale >= 1000)) return 0;
    const auto fromChart = static_cast<float>(compilationScale * metresPerDisplayPixel) * limit.compilationFactor;
    // A detailed fallback cell can contribute significant regional features.
    // Bound the contextual limit for a coarse cell containing local details.
    const auto minimum = limit.metresPerPixel * (inland ? 1.F : 0.5F);
    return std::clamp(fromChart, minimum, 3 * limit.metresPerPixel);
}

VisibilityMetadata pointVisibility(const EncPoint& point, float compilationScale, unsigned usageBand, bool inland) {
    const auto limits = classify(point, usageBand, inland);
    const auto originalScale = get(point, "PORTRAYAL_SOURCE_SCALE");
    const auto source = visibilityDenominator(originalScale.empty() ? get(point, "SCAMIN") : originalScale);
    const auto rule = visibilityDenominator(get(point, "PORTRAYAL_RULE_SCALE"));
    return {.feature = pointIdentity(point),
            .parent = number<std::uint64_t>(get(point, "PORTRAYAL_PARENT_FEATURE")).value_or(0),
            .sourceScale = source, .ruleScale = rule,
            .fallbackMpp = limits.metresPerPixel, .compilationMpp = compilationLimit(compilationScale, limits, inland),
            .category = limits.type, .source = source == 0 ? ScaleSource::none :
                (point.native_s101 ? ScaleSource::s101 : ScaleSource::s57),
            .mandatory = get(point, "PORTRAYAL_DISPLAY_BASE") == "1",
            .ruleOverridesSource = get(point, "PORTRAYAL_UNBOUNDED_BASE") == "1"};
}

bool displayBase(std::string_view group) {
    // The loaded S-101 portrayal catalogue reserves 10000–19999 for Display Base.
    const auto code = number<int>(group.substr(0, group.find(',')));
    return code && *code >= 10'000 && *code < 20'000;
}

float drawingScale(const VisibilityMetadata& visibility) {
    const auto source = visibility.ruleOverridesSource ? 0.F : static_cast<float>(visibility.sourceScale);
    return stricter_scale_limit(source, static_cast<float>(visibility.ruleScale));
}

VisibilityMetadata annotationVisibility(VisibilityMetadata feature, bool lightDescription, bool name) {
    using enum VisibilityClass;
    const bool geographicName = name && (feature.category == majorGeographic || feature.category == geographic ||
                                        feature.category == routing || feature.category == infrastructure);
    feature.parent = feature.feature;
    feature.mandatory = false;
    if (geographicName) return feature;
    const float limit = lightDescription ? 5.F : (name ? 15.F : 10.F);
    feature.category = lightDescription ? lightText : annotation;
    feature.fallbackMpp = feature.fallbackMpp > 0 ? std::min(limit, feature.fallbackMpp) : limit;
    feature.compilationMpp = feature.compilationMpp > 0 ? std::min(2 * limit, feature.compilationMpp) : 2 * limit;
    return feature;
}

struct Placement {
    int priority{12};
    float x{};
    float y{};
    float rotation_degrees{};
    float max_scale{};
    float scale{1.0F};
    float world_units_per_pixel{};
    float text_vertical_offset{};
    float font_mm{3.51F};
    int text_horizontal{1};
    int text_vertical{2};
    bool magenta_text{};
    std::uint32_t rule_scale{};
    bool display_base{};
    bool ignores_source_scale{};
};

VisibilityMetadata instructionVisibility(VisibilityMetadata feature, const Placement& placement) {
    if (placement.rule_scale > 0) feature.ruleScale = placement.rule_scale;
    feature.mandatory |= placement.display_base;
    feature.ruleOverridesSource |= placement.ignores_source_scale;
    return feature;
}

void instructions(std::string_view list, Placement& placement, float feature_scale, auto emit, auto geometry) {
    while (!list.empty()) {
        const auto separator = list.find(';');
        const auto operation = list.substr(0, separator);
        const auto colon = operation.find(':');
        const auto verb = operation.substr(0, colon);
        if (colon != std::string_view::npos) {
            const auto argument = operation.substr(colon + 1);
            const auto comma = argument.find(',');
            if (verb == "PointInstruction") {
                emit(argument.substr(0, comma), placement);
            } else if (verb == "LocalOffset" && comma != std::string_view::npos) {
                placement.x = number<float>(argument.substr(0, comma)).value_or(0);
                placement.y = number<float>(argument.substr(comma + 1)).value_or(0);
            } else if (verb == "Rotation" && comma != std::string_view::npos) {
                placement.rotation_degrees = number<float>(argument.substr(comma + 1)).value_or(0);
            } else if (verb == "DrawingPriority") {
                placement.priority = std::clamp(number<int>(argument).value_or(12), 0, 31);
            } else if (verb == "ViewingGroup") {
                placement.display_base = displayBase(argument);
            } else if (verb == "ScaleMinimum") {
                placement.rule_scale = visibilityDenominator(argument);
                placement.ignores_source_scale = placement.display_base &&
                    number<double>(argument).value_or(0) == catalogueScaleInfinity;
                placement.max_scale = placement.ignores_source_scale ? 0.F :
                    stricter_scale_limit(feature_scale, static_cast<float>(placement.rule_scale));
            } else if (verb == "ScaleFactor") {
                placement.scale = std::clamp(number<float>(argument).value_or(1), 0.25F, 4.0F);
            } else if (verb == "TextAlignHorizontal") {
                placement.text_horizontal = argument == "Start" ? 3 : argument == "End" ? 2 : 1;
            } else if (verb == "TextAlignVertical") {
                placement.text_vertical = argument == "Top" ? 3 : argument == "Bottom" ? 1 : 2;
            } else if (verb == "TextVerticalOffset") {
                placement.text_vertical_offset = number<float>(argument).value_or(0);
            } else if (verb == "FontSize") {
                placement.font_mm = 0.351F * number<float>(argument).value_or(10);
            } else if (verb == "FontColor") {
                placement.magenta_text = argument == "CHMGD";
            } else {
                geometry(verb, argument);
            }
        } else if (verb == "ClearGeometry") {
            geometry(verb, std::string_view{});
        }
        if (separator == std::string_view::npos) {
            break;
        }
        list.remove_prefix(separator + 1U);
    }
}

constexpr std::string_view missing_symbol = "QUESMRK1";

struct PlanePoint {
    double x;
    double y;
};

class PointGeometry {
public:
    PointGeometry(const EncPoint& point, const PortrayalAtlas& atlas, EncScene& scene, bool enabled,
                  bool runtime)
        : origin_{point.x, point.y}, atlas_(atlas), triangles_(scene.triangles),
          metadata_(scene.pointRuns), firstRun_(metadata_.size()), runtime_(runtime),
          scale_(enabled ? number<double>(get(point, "PORTRAYAL_METRES_PER_MM")).value_or(14.0) : 0.0),
          source_record_(point.source_record) {}

    bool instruction(std::string_view operation, std::string_view argument, float max_scale,
                     VisibilityMetadata visibility) {
        if (!(scale_ > 0)) {
            return false;
        }
        const auto fields = split(argument);
        if (operation == "ArcByRadius") {
            center_ = {origin_.x + number<double>(fields[0]).value_or(0) * scale_,
                       origin_.y + number<double>(fields[1]).value_or(0) * scale_};
            radius_ = number<double>(fields[2]).value_or(0) * scale_;
            direction_ = number<double>(fields[3]).value_or(0);
            sweep_ = std::clamp(number<double>(fields[4]).value_or(0), -360.0, 360.0);
            geometry_ = Geometry::arc;
        } else if (operation == "AugmentedRay") {
            direction_ = number<double>(fields[1]).value_or(0);
            geographic_ray_ = fields[2] == "GeographicCRS";
            const auto world_scale = fields[2] == "LocalCRS" ? scale_ : 1.0;
            length_ = number<double>(fields[3]).value_or(0) * world_scale;
            geometry_ = Geometry::ray;
        } else if (operation == "SimpleLineStyle") {
            dash_ = fields[0] == "dash";
            width_ = number<double>(fields[1]).value_or(0) * scale_;
            color_ = atlas_.colors.color(fields[2]);
        } else if (operation == "LineInstruction" && argument == "_simple_" && width_ > 0 && color_ != 0) {
            max_scale_ = max_scale;
            visibility_ = visibility;
            visibility_.parent = visibility.feature;
            visibility_.dependentGeometry = true;
            if (geometry_ == Geometry::arc && radius_ > 0 && sweep_ != 0) {
                return arc();
            }
            if (geometry_ == Geometry::ray && length_ > 0) {
                return ray();
            }
        } else if (operation == "ClearGeometry") {
            geometry_ = Geometry::none;
        }
        return false;
    }

    [[nodiscard]] std::optional<PlanePoint> geographic_ray_end() const { return geographic_ray_end_; }

private:
    enum class Geometry { none, ray, arc };

    static std::array<std::string_view, 5> split(std::string_view arguments) {
        std::array<std::string_view, 5> fields{};
        for (auto& field : fields) {
            const auto comma = arguments.find(',');
            field = arguments.substr(0, comma);
            if (comma == std::string_view::npos) {
                break;
            }
            arguments.remove_prefix(comma + 1);
        }
        return fields;
    }

    static PlanePoint offset(PlanePoint origin, double bearing, double distance) {
        const double angle = bearing * (std::numbers::pi / 180.0);
        return {origin.x + std::sin(angle) * distance, origin.y + std::cos(angle) * distance};
    }

    void quad(PlanePoint a, PlanePoint b, PlanePoint c, PlanePoint d) {
        const std::array<PlanePoint, 6> vertices{a, b, c, b, d, c};
        for (const auto& point : vertices) {
            triangles_.push_back({.x = static_cast<float>(point.x), .y = static_cast<float>(point.y),
                                  .color = color_, .layer = ChartLayer::symbols, .max_scale = max_scale_,
                                  .source_record = source_record_});
        }
        if (runtime_) {
            const auto first = triangles_.size() / 3 - 2;
            if (metadata_.size() == firstRun_ || metadata_.back().visibility != visibility_ ||
                metadata_.back().first + metadata_.back().count != first) {
                metadata_.push_back({first, 2, visibility_});
            } else {
                metadata_.back().count += 2;
            }
        }
    }

    bool arc() {
        const int parts = static_cast<int>(std::ceil(std::abs(sweep_) / 3));
        const auto half = width_ / 2;
        const auto near = std::max(0.0, radius_ - half);
        const auto far = radius_ + half;
        for (int i = 0; i < parts; ++i) {
            if (dash_ && i % 3 == 2) {
                continue;
            }
            const auto start = direction_ + sweep_ * i / parts;
            const auto end = direction_ + sweep_ * (i + 1) / parts;
            quad(offset(center_, start, near), offset(center_, start, far),
                 offset(center_, end, near), offset(center_, end, far));
        }
        return true;
    }

    bool ray() {
        // The catalogue emits a short local leg for ordinary light sectors and a
        // distance in metres for a directional light.
        if (geographic_ray_) {
            geographic_ray_end_ = offset(origin_, direction_, length_);
        }
        const auto increment = dash_ ? std::max(width_ * 9, length_ / 2'000) : length_;
        const auto extent = dash_ ? increment * 2 / 3 : length_;
        for (double distance = 0; distance < length_; distance += increment) {
            const auto start = offset(origin_, direction_, distance);
            const auto end = offset(origin_, direction_, std::min(distance + extent, length_));
            quad(offset(start, direction_ - 90, width_ / 2), offset(start, direction_ + 90, width_ / 2),
                 offset(end, direction_ - 90, width_ / 2), offset(end, direction_ + 90, width_ / 2));
        }
        return true;
    }

    PlanePoint origin_;
    const PortrayalAtlas& atlas_;
    std::vector<ChartVertex>& triangles_;
    std::vector<PointTriangleRun>& metadata_;
    std::size_t firstRun_;
    bool runtime_;
    double scale_;
    std::uint32_t source_record_;
    VisibilityMetadata visibility_{};
    float max_scale_{};
    PlanePoint center_{};
    Geometry geometry_{};
    double radius_{};
    double direction_{};
    double sweep_{};
    double length_{};
    double width_{};
    std::uint32_t color_{};
    bool dash_{};
    bool geographic_ray_{};
    std::optional<PlanePoint> geographic_ray_end_;
};

enum class LabelOrder { demonstration, navigation, sounding, feature_name, berth_name, other };
constexpr std::size_t sounding_layer = 18;
constexpr std::size_t text_layer = 30;

bool is_feature_name(LabelOrder order) {
    return order == LabelOrder::feature_name || order == LabelOrder::berth_name;
}

LabelOrder feature_name_order(std::string_view feature_class) {
    return feature_class == "ACHBRT" || feature_class == "BERTHS" ?
        LabelOrder::berth_name : LabelOrder::feature_name;
}

LayoutKind layout_kind(LabelOrder order) {
    switch (order) {
    case LabelOrder::navigation: return LayoutKind::navigationText;
    case LabelOrder::sounding: return LayoutKind::sounding;
    case LabelOrder::feature_name: return LayoutKind::name;
    case LabelOrder::berth_name: return LayoutKind::berthName;
    default: return LayoutKind::text;
    }
}

LayoutKind markKind(VisibilityClass category) {
    using enum VisibilityClass;
    return category == landfall || category == offshoreAid || category == channelAid ? LayoutKind::aid : LayoutKind::symbol;
}

struct LightLabelObstacles {
    std::optional<PlanePoint> ray_end;
    std::optional<ChartBounds> flare;
};

struct LabelFootprint {
    ChartBounds pixels;
    float x;
    float y;
    float world_units_per_pixel;
    float max_scale;
    std::size_t layer;
    std::size_t first;
    std::size_t last;
    LabelOrder order;
    float rank;
    bool movable;
    LightLabelObstacles light;
    bool paperCaption{};
};

struct SymbolOutput {
    const PortrayalAtlas& atlas;
    MappingStats stats;
    std::array<std::vector<SymbolInstance>, 32> layers;
    std::vector<LabelFootprint> labels;
    std::uint32_t next_group{};
    std::uint32_t source_record{};
    std::uint64_t sourceOrder{};
    VisibilityMetadata visibility{};

    bool emit(std::string_view name, float world_x, float world_y, const Placement& placement,
              bool count_missing = true) {
        const auto symbol = atlas.symbols.find(std::string(name));
        if (symbol == atlas.symbols.end()) {
            stats.missing_symbols += count_missing ? 1U : 0U;
            return false;
        }
        const auto& entry = symbol->second;
        const auto angle = placement.rotation_degrees * rad_per_degree;
        const auto sin_angle = std::sin(angle);
        const auto cos_angle = std::cos(angle);
        const auto dx = placement.x * portrayal_pixels_per_mm;
        const auto dy = -placement.y * portrayal_pixels_per_mm;
        // The Vulkan shader rotates the quad about its feature position. Convert the
        // portrayal-space offset back into that quad's local coordinate system.
        auto& layer = layers[static_cast<std::size_t>(placement.priority)];
        auto& instance = layer.emplace_back(
            world_x, world_y, entry.width * placement.scale, entry.height * placement.scale,
            entry.anchor_x * placement.scale - (cos_angle * dx + sin_angle * dy),
            entry.anchor_y * placement.scale - (cos_angle * dy - sin_angle * dx),
            entry.u0, entry.v0, entry.u1, entry.v1, angle, placement.max_scale,
            placement.world_units_per_pixel);
        instance.source_record = source_record;
        instance.sourceOrder = sourceOrder;
        instance.portrayalPriority = static_cast<std::uint8_t>(placement.priority);
        instance.visibility = visibility;
        return true;
    }

    void mark(std::size_t layer, std::uint32_t group, LayoutKind kind) {
        auto& instance = layers[layer].back();
        instance.layout_group = group;
        instance.layout_kind = kind;
    }

    void prepare_view_labels() {
        std::unordered_set<std::uint64_t> bodies;
        for (auto& layer : layers) {
            for (auto& symbol : layer) {
                if (symbol.visibility.feature == 0 || symbol.layer == ChartLayer::soundings ||
                    &layer == &layers[text_layer]) continue;
                bodies.insert(symbol.visibility.feature);
                if (symbol.layout_group == 0) {
                    symbol.layout_group = ++next_group;
                    symbol.layout_kind = markKind(symbol.visibility.category);
                }
            }
        }
        for (const auto& label : labels) {
            const auto group = ++next_group;
            const auto kind = layout_kind(label.order);
            for (auto i = label.first; i < label.last; ++i) {
                auto& symbol = layers[label.layer][i];
                symbol.layout_group = group;
                symbol.layout_kind = kind;
                symbol.layout_rank = label.rank;
                symbol.layout_movable = label.movable;
                // A named feature may have no marker. Such a label can stand
                // on its own, while labels of drawn marks follow the body.
                auto& visibility = symbol.visibility;
                if (visibility.parent == visibility.feature && !bodies.contains(visibility.feature)) visibility.parent = 0;
            }
        }
    }

    void label_footprint(std::size_t layer, std::size_t first, LabelOrder order, float rank,
                         bool movable, LightLabelObstacles light = {}, bool paperCaption = false) {
        const auto& instances = layers[layer];
        if (first == instances.size()) {
            return;
        }
        const auto& head = instances[first];
        ChartBounds offsets{-head.anchor_x, -head.anchor_y,
                            head.width - head.anchor_x, head.height - head.anchor_y};
        for (auto i = first + 1; i < instances.size(); ++i) {
            const auto& glyph = instances[i];
            offsets.min_x = std::min(offsets.min_x, -glyph.anchor_x);
            offsets.min_y = std::min(offsets.min_y, -glyph.anchor_y);
            offsets.max_x = std::max(offsets.max_x, glyph.width - glyph.anchor_x);
            offsets.max_y = std::max(offsets.max_y, glyph.height - glyph.anchor_y);
        }
        labels.push_back({offsets, head.x, head.y, head.world_units_per_pixel, head.max_scale,
                          layer, first, instances.size(), order, rank, movable, light, paperCaption});
    }

    void emit_motif(const EncPoint& point) {
        const auto& motif = *point.motif;
        const int priority = motif.clip ? 1 : 13;
        if (!emit(motif.glyph, point.x, point.y,
                  {.priority = priority, .rotation_degrees = motif.rotation_degrees, .max_scale = motif.max_scale})) {
            return;
        }
        auto& layer = layers[static_cast<std::size_t>(priority)];
        auto& instance = layer.back();
        instance.world_units_per_pixel = motif.metres_per_mm / portrayal_pixels_per_mm;
        instance.clip_triangle = motif.clip_triangle;
        if (!motif.clip || motif.clip_triangle != SymbolClipTriangle{}) {
            return;
        }

        const auto& bounds = *motif.clip;
        const auto scale = instance.world_units_per_pixel;
        const auto left = std::max(0.0F, (bounds.min_x - point.x) / scale + instance.anchor_x);
        const auto right = std::min(instance.width, (bounds.max_x - point.x) / scale + instance.anchor_x);
        const auto top = std::max(0.0F, (point.y - bounds.max_y) / scale + instance.anchor_y);
        const auto bottom = std::min(instance.height, (point.y - bounds.min_y) / scale + instance.anchor_y);
        if (right <= left || bottom <= top) {
            layer.pop_back();
            return;
        }
        const auto width = instance.width;
        const auto height = instance.height;
        const auto u0 = instance.u0;
        const auto v0 = instance.v0;
        instance.u0 = std::lerp(u0, instance.u1, left / width);
        instance.u1 = std::lerp(u0, instance.u1, right / width);
        instance.v0 = std::lerp(v0, instance.v1, top / height);
        instance.v1 = std::lerp(v0, instance.v1, bottom / height);
        instance.width = right - left;
        instance.height = bottom - top;
        instance.anchor_x -= left;
        instance.anchor_y -= top;
    }
};

// Apply a shared label layout during preprocessing. Every glyph in a word gets
// the same placement and visibility scale in the Vulkan and PDF paths.
constexpr float label_gap = 1.5F;

float pixel_scale(const LabelFootprint& label, float scale_denominator) {
    const float screen_scale = scale_denominator * metresPerDisplayPixel;
    if (label.world_units_per_pixel > 0.0F) {
        return label.world_units_per_pixel;
    }
    return label.world_units_per_pixel < 0.0F
        ? std::min(-label.world_units_per_pixel, screen_scale) : screen_scale;
}

ChartBounds label_bounds(const LabelFootprint& label, float scale_denominator) {
    const auto scale = pixel_scale(label, scale_denominator);
    return {label.x + (label.pixels.min_x - label_gap) * scale,
            label.y - (label.pixels.max_y + label_gap) * scale,
            label.x + (label.pixels.max_x + label_gap) * scale,
            label.y - (label.pixels.min_y - label_gap) * scale};
}

bool label_intersection(const ChartBounds& left, const ChartBounds& right) {
    return left.min_x < right.max_x && left.max_x > right.min_x &&
           left.min_y < right.max_y && left.max_y > right.min_y;
}

ChartBounds rotated_symbol_bounds(const SymbolInstance& symbol) {
    const float sine = std::sin(symbol.rotation);
    const float cosine = std::cos(symbol.rotation);
    const float x = symbol.width / 2.0F - symbol.anchor_x;
    const float y = symbol.height / 2.0F - symbol.anchor_y;
    const float center_x = cosine * x - sine * y;
    const float center_y = sine * x + cosine * y;
    const float half_width = (std::abs(cosine) * symbol.width + std::abs(sine) * symbol.height) / 2.0F;
    const float half_height = (std::abs(sine) * symbol.width + std::abs(cosine) * symbol.height) / 2.0F;
    return {center_x - half_width, center_y - half_height, center_x + half_width, center_y + half_height};
}

bool label_crosses_light_ray(const LabelFootprint& label, float scale) {
    if (!label.light.ray_end) {
        return false;
    }
    const auto bounds = label_bounds(label, scale);
    double first = 0.0;
    double last = 1.0;
    // Clip the finite ray to the label's padded bounds on both axes.
    const auto clip = [&](double origin, double end, float low, float high) {
        if (origin == end) {
            return origin >= low && origin <= high;
        }
        const auto low_crossing = (low - origin) / (end - origin);
        const auto high_crossing = (high - origin) / (end - origin);
        const auto [enter, leave] = std::minmax(low_crossing, high_crossing);
        first = std::max(first, enter);
        last = std::min(last, leave);
        return first <= last;
    };
    return clip(label.x, label.light.ray_end->x, bounds.min_x, bounds.max_x) &&
           clip(label.y, label.light.ray_end->y, bounds.min_y, bounds.max_y);
}

bool label_intersection_at_any_zoom(const LabelFootprint& left, const LabelFootprint& right,
                                    float widest_scale) {
    if (left.world_units_per_pixel != 0.0F || right.world_units_per_pixel != 0.0F) {
        return label_intersection(label_bounds(left, widest_scale), label_bounds(right, widest_scale));
    }

    // For fixed-size screen glyphs each bounding-box edge varies linearly in
    // chart coordinates as the scale changes. Intersect the four overlap ranges
    // so an offset label cannot cross another while zooming.
    double lower = 0.0;
    double upper = widest_scale * metresPerDisplayPixel;
    const auto overlaps_axis = [&](double anchor_delta, float left_min, float right_max) {
        const auto edge_delta = left_min - right_max - 2.0F * label_gap;
        if (edge_delta > 0.0F) {
            upper = std::min(upper, -anchor_delta / edge_delta);
        } else if (edge_delta < 0.0F) {
            lower = std::max(lower, -anchor_delta / edge_delta);
        } else if (anchor_delta >= 0.0) {
            return false;
        }
        return lower < upper;
    };
    const double dx = static_cast<double>(left.x) - right.x;
    const double dy = static_cast<double>(right.y) - left.y;
    return overlaps_axis(dx, left.pixels.min_x, right.pixels.max_x) &&
           overlaps_axis(-dx, right.pixels.min_x, left.pixels.max_x) &&
           overlaps_axis(dy, left.pixels.min_y, right.pixels.max_y) &&
           overlaps_axis(-dy, right.pixels.min_y, left.pixels.max_y);
}

class LabelIndex {
public:
    LabelIndex(float cell_size, bool chart1) : cell_size_(cell_size), chart1_(chart1) {}

    [[nodiscard]] bool overlaps(const LabelFootprint& label, float scale_denominator) const {
        const auto bounds = envelope(label, scale_denominator);
        return visit(bounds, [&](auto id) {
            const auto cell = cells_.find(id);
            return cell != cells_.end() && std::ranges::any_of(cell->second, [&](const auto* other) {
                const auto shared_scale = std::min(scale_denominator, other->max_scale);
                return chart1_
                    ? label_intersection(label_bounds(label, shared_scale), label_bounds(*other, shared_scale))
                    : label_intersection_at_any_zoom(label, *other, shared_scale);
            });
        });
    }

    void insert(const LabelFootprint& label) {
        visit(envelope(label, label.max_scale), [&](auto id) {
            cells_[id].push_back(&label);
            return false;
        });
    }

private:
    static ChartBounds envelope(const LabelFootprint& label, float scale_denominator) {
        auto bounds = label_bounds(label, scale_denominator);
        bounds.min_x = std::min(bounds.min_x, label.x);
        bounds.min_y = std::min(bounds.min_y, label.y);
        bounds.max_x = std::max(bounds.max_x, label.x);
        bounds.max_y = std::max(bounds.max_y, label.y);
        return bounds;
    }

    bool visit(const ChartBounds& bounds, auto callback) const {
        const auto bin = [&](float value) { return static_cast<std::int32_t>(std::floor(value / cell_size_)); };
        for (auto y = bin(bounds.min_y), last = bin(bounds.max_y); y <= last; ++y) {
            for (auto x = bin(bounds.min_x), end = bin(bounds.max_x); x <= end; ++x) {
                const auto id = (static_cast<std::uint64_t>(static_cast<std::uint32_t>(y)) << 32U) |
                                static_cast<std::uint32_t>(x);
                if (callback(id)) {
                    return true;
                }
            }
        }
        return false;
    }

    float cell_size_;
    bool chart1_;
    std::unordered_map<std::uint64_t, std::vector<const LabelFootprint*>> cells_;
};

std::optional<PlanePoint> label_offset(LabelFootprint label, const LabelIndex& labels, const LabelIndex& marks) {
    const auto original = label.pixels;
    const bool feature_name = is_feature_name(label.order);
    const auto available = [&] {
        return !labels.overlaps(label, label.max_scale) &&
            (!feature_name || !marks.overlaps(label, label.max_scale)) &&
            (!label.light.flare || !label_intersection(label.pixels, *label.light.flare)) &&
            !label_crosses_light_ray(label, label.max_scale);
    };
    if (available()) return PlanePoint{};
    if (!label.movable) return std::nullopt;

    const double row = original.max_y - original.min_y + 2 * label_gap;
    const double right = 12 - original.min_x;
    const double left = -12 - original.max_x;
    const double center = -(original.min_x + original.max_x) / 2;
    const std::array alternatives{
        PlanePoint{0, -row}, PlanePoint{0, row}, PlanePoint{right, 0}, PlanePoint{left, 0},
        PlanePoint{right, -row}, PlanePoint{left, -row}, PlanePoint{right, row}, PlanePoint{left, row},
        PlanePoint{center, -row}, PlanePoint{center, row}, PlanePoint{center, -2 * row}, PlanePoint{center, 2 * row},
        PlanePoint{0, -2 * row}, PlanePoint{0, 2 * row}, PlanePoint{0, -3 * row}, PlanePoint{0, 3 * row},
        PlanePoint{right, -2 * row}, PlanePoint{left, -2 * row}, PlanePoint{right, 2 * row}, PlanePoint{left, 2 * row},
        PlanePoint{right + 18, -row}, PlanePoint{left - 18, -row},
        PlanePoint{right + 18, row}, PlanePoint{left - 18, row},
    };
    for (const auto offset : alternatives) {
        const auto x = static_cast<float>(offset.x);
        const auto y = static_cast<float>(offset.y);
        label.pixels = {original.min_x + x, original.min_y + y, original.max_x + x, original.max_y + y};
        if (available()) return offset;
    }
    return std::nullopt;
}

float shiftChartOneLabel(LabelFootprint& label, const auto& overlaps) {
    const auto blocked = [&] {
        return (label.light.flare && label_intersection(label.pixels, *label.light.flare)) ||
               label_crosses_light_ray(label, label.max_scale) || overlaps();
    };
    if (!label.movable || !blocked()) return 0;
    const auto original = label.pixels;
    const auto height = original.max_y - original.min_y + 2.0F * label_gap;
    for (const auto rows : {1.0F, -1.0F, 2.0F, -2.0F, 2.5F, -2.5F}) {
        const auto shift = rows * height;
        label.pixels.min_y = original.min_y + shift;
        label.pixels.max_y = original.max_y + shift;
        if (!blocked()) return shift;
    }
    label.pixels = original;
    return 0;
}

void layout_labels(SymbolOutput& output, float compilation_scale, bool chart1) {
    std::ranges::stable_sort(output.labels, [chart1](const auto& a, const auto& b) {
        if (chart1 && a.movable != b.movable) {
            return !a.movable;
        }
        return a.order == b.order ? a.rank < b.rank : a.order < b.order;
    });
    const auto index_scale = std::max(compilation_scale, 1000.0F);
    const auto bin_size = std::max(4.0F, static_cast<float>(index_scale * metresPerDisplayPixel * 100));
    LabelIndex index(bin_size, chart1);
    LabelIndex marks(bin_size, false);
    std::vector<LabelFootprint> mark_footprints;
    if (!chart1 && std::ranges::any_of(output.labels, [](const auto& label) {
            return is_feature_name(label.order);
        })) {
        for (std::size_t layer = 0; layer < text_layer; ++layer) {
            // Only soundings accepted by the text layout can obstruct names.
            if (layer == sounding_layer) continue;
            for (const auto& symbol : output.layers[layer]) {
                if (symbol.world_units_per_pixel != 0 || symbol.clip_triangle != SymbolClipTriangle{}) continue;
                LabelFootprint mark{};
                mark.pixels = rotated_symbol_bounds(symbol);
                mark.x = symbol.x;
                mark.y = symbol.y;
                mark.max_scale = symbol.max_scale > 0 ? std::min(symbol.max_scale, 4 * index_scale) : 4 * index_scale;
                mark_footprints.push_back(mark);
            }
        }
        for (const auto& mark : mark_footprints) marks.insert(mark);
    }
    for (auto& label : output.labels) {
        auto& layer = output.layers[label.layer];
        const auto original_scale = label.max_scale;
        if (chart1) {
            label.max_scale = index_scale;
            const auto shift = shiftChartOneLabel(label, [&] { return index.overlaps(label, label.max_scale); });
            if (shift != 0) {
                for (auto i = label.first; i < label.last; ++i) layer[i].anchor_y -= shift;
            }
            index.insert(label);
            continue;
        }

        // Test visibility at successively closer scales while honoring SCAMIN.
        // Accepted ranges are cached in the ordinary Vulkan symbol buffer.
        const auto feature_name = is_feature_name(label.order);
        const auto near_compilation = index_scale * (feature_name ? 4.0F : 2.0F);
        label.max_scale = original_scale > 0.0F ? std::min(original_scale, near_compilation) : near_compilation;
        auto offset = label_offset(label, index, marks);
        float blocked_scale = label.max_scale;
        while (!offset && label.max_scale > 100.0F) {
            blocked_scale = label.max_scale;
            label.max_scale *= label.movable ? 0.7F : 0.5F;
            offset = label_offset(label, index, marks);
        }
        if (offset) {
            // Find the widest usable scale so a name near a threshold does not
            // disappear for an entire coarse step of the initial search.
            for (int step = 0; feature_name && step < 5 && blocked_scale - label.max_scale > 50; ++step) {
                auto wider = label;
                wider.max_scale = std::midpoint(label.max_scale, blocked_scale);
                if (const auto candidate = label_offset(wider, index, marks)) {
                    label.max_scale = wider.max_scale;
                    offset = candidate;
                } else {
                    blocked_scale = wider.max_scale;
                }
            }
            const auto x = static_cast<float>(offset->x);
            const auto y = static_cast<float>(offset->y);
            label.pixels.min_x += x;
            label.pixels.max_x += x;
            label.pixels.min_y += y;
            label.pixels.max_y += y;
            for (auto i = label.first; i < label.last; ++i) {
                layer[i].anchor_x -= x;
                layer[i].anchor_y -= y;
            }
            index.insert(label);
        }
        for (auto i = label.first; i < label.last; ++i) {
            layer[i].max_scale = offset ? label.max_scale : -1.0F;
        }
    }
    for (auto& layer : output.layers) {
        std::erase_if(layer, [](const auto& instance) { return instance.max_scale < 0.0F; });
    }
}

std::uint64_t position_key(float x, float y) {
    return (static_cast<std::uint64_t>(std::bit_cast<std::uint32_t>(x)) << 32U) | std::bit_cast<std::uint32_t>(y);
}

std::uint64_t position_key(const EncPoint& point) { return position_key(point.x, point.y); }

struct LightLocation {
    const EncPoint* first_light{};
    const char* first_rule{};
    const char* second_rule{};
    int descriptions{};

    void add(const EncPoint& light) {
        const auto* rule = feature_code(light);
        if (std::string_view(rule) == "LightSectored") {
            return;
        }
        if (first_light) {
            second_rule = rule;
        } else {
            first_light = &light;
            first_rule = rule;
        }
    }

    [[nodiscard]] const char* neighbor(const EncPoint& light) const {
        return &light == first_light ? second_rule : first_rule;
    }
};

using SectorKey = std::pair<std::string_view, std::string_view>;
using SectorGroups = std::map<SectorKey, std::vector<const EncPoint*>>;

SectorKey sector_key(const EncPoint& point) {
    return {get(point, "PORTRAYAL_SECTOR_GROUP"), get(point, "SCAMIN")};
}

SectorGroups sector_groups(std::span<const EncPoint> points) {
    SectorGroups groups;
    for (const auto& point : points) {
        if (point.acronym != "LIGHTS") continue;
        const auto group = sector_key(point);
        if (group.first.empty() || std::string_view(feature_code(point)) != "LightSectored") continue;
        const auto visibility = integer_list(get(point, "LITVIS"));
        // Obscured light sectors retain their own display. S-65 §12.8.6.1
        // specifies that they are omitted from the combined S-101 feature.
        if (std::ranges::find(visibility, 7) == visibility.end()) {
            groups[group].push_back(&point);
        }
    }
    std::erase_if(groups, [](const auto& item) {
        const auto& members = item.second;
        if (members.size() < 2) return true;
        // Keep feature-level properties on the source feature when a combined
        // portrayal could change their meaning or when display lifetimes differ.
        constexpr std::array attributes{"CATLIT", "HEIGHT", "VERDAT", "STATUS", "OBJNAM", "NOBJNM", "EXCLIT", "MLTYLT",
            "SCAMIN", "SCAMAX", "DATSTA", "DATEND", "PERSTA", "PEREND", "MARSYS"};
        const auto& first = *members.front();
        return std::ranges::any_of(members, [&](const EncPoint* member) {
            return position_key(*member) != position_key(first) ||
                !std::ranges::all_of(attributes, [&](const char* key) { return get(*member, key) == get(first, key); });
        });
    });
    return groups;
}

bool buoy_or_beacon(const EncPoint& point) {
    return point.acronym.starts_with("BOY") || point.acronym.starts_with("BCN") ||
           point.acronym == "LITFLT" ||
           (point.acronym == "MORFAC" && get(point, "CATMOR") == "7");
}

void feature_references(const EncPoint& point, auto visit) {
    auto links = get(point, "LNAM_REFS");
    if (links.starts_with('(') && links.ends_with(')')) {
        const auto start = links.find(':');
        if (start == std::string_view::npos) {
            return;
        }
        links = links.substr(start + 1, links.size() - start - 2);
    }
    while (!links.empty()) {
        const auto comma = links.find(',');
        visit(trimmed(links.substr(0, comma)));
        if (comma == std::string_view::npos) {
            return;
        }
        links.remove_prefix(comma + 1);
    }
}

class TopmarkAssociations {
public:
    explicit TopmarkAssociations(const std::vector<EncPoint>& points) {
        std::unordered_map<std::string_view, const EncPoint*> ids;
        for (const auto& point : points) {
            if (const auto id = get(point, "LNAM"); !id.empty()) {
                ids.try_emplace(id, &point);
            }
        }
        for (const auto& point : points) {
            feature_references(point, [&](std::string_view id) {
                const auto linked = ids.find(id);
                if (linked == ids.end()) {
                    return;
                }
                const auto* other = linked->second;
                if (point.acronym == "TOPMAR" && buoy_or_beacon(*other)) {
                    link(*other, point);
                } else if (other->acronym == "TOPMAR" && buoy_or_beacon(point)) {
                    link(point, *other);
                }
            });
        }
        const auto addUnique = [](auto& positions, const EncPoint& point) {
            auto [position, inserted] = positions.try_emplace(position_key(point), &point);
            if (!inserted) position->second = nullptr;
        };
        std::unordered_map<std::uint64_t, const EncPoint*> marks, availableSupports;
        for (const auto& point : points) {
            if (point.acronym == "TOPMAR" && !attached_.contains(&point)) addUnique(marks, point);
            if (buoy_or_beacon(point) && !supports_.contains(&point)) addUnique(availableSupports, point);
        }
        for (const auto& [anchor, mark] : marks) {
            const auto support = availableSupports.find(anchor);
            if (mark && support != availableSupports.end() && support->second) link(*support->second, *mark);
        }
    }

    [[nodiscard]] bool attached(const EncPoint& point) const { return attached_.contains(&point); }

    [[nodiscard]] const EncPoint* mark(const EncPoint& point) const {
        const auto found = supports_.find(&point);
        return found != supports_.end() ? found->second : nullptr;
    }

private:
    void link(const EncPoint& support, const EncPoint& mark) {
        const auto inserted = supports_.try_emplace(&support, &mark);
        if (inserted.first->second == &mark) {
            attached_.insert(&mark);
        }
    }

    std::unordered_map<const EncPoint*, const EncPoint*> supports_;
    std::unordered_set<const EncPoint*> attached_;
};

bool label(SymbolOutput& output, const EncPoint& point, const Chart1PointInstruction& command,
           float max_scale) {
    const auto& font = chart1_font_metrics();
    // S-52 specifies the height of a capital letter, while the S-101 font
    // size is an em size. Both paths use the same nominal glyph atlas.
    const auto reference_size = command.s52_text ? font.cap_height_mm : chart1_reference_text_mm;
    const auto scale = command.text_body_mm / reference_size;
    struct Glyph {
        std::string name;
        float advance_mm;
    };
    std::vector<Glyph> glyphs;
    glyphs.reserve(command.text.size());
    float width_mm = 0.0F;
    const auto end = command.text.data() + command.text.size();
    for (auto cursor = command.text.data(); cursor < end;) {
        auto code = g_utf8_get_char_validated(cursor, end - cursor);
        if (code == static_cast<gunichar>(-1) || code == static_cast<gunichar>(-2)) {
            code = U'?';
            ++cursor;
        } else {
            cursor = g_utf8_next_char(cursor);
            if (g_unichar_isspace(code)) {
                code = U' ';
            } else if (!chart1_glyph_supported(code)) {
                code = U'?';
            }
        }
        auto name = chart1_glyph_name(code, command.magenta);
        const auto advance = output.atlas.symbols.at(name).advance * scale / portrayal_pixels_per_mm;
        if (code == U' ') {
            name.clear();
        }
        glyphs.push_back({std::move(name), advance});
        width_mm += advance;
    }
    float left = command.offset_x_mm;
    if (command.horizontal_justification == 1) {
        left -= width_mm / 2.0F;
    } else if (command.horizontal_justification == 2) {
        left -= width_mm;
    }
    const auto ascent = command.s52_text ? font.cap_height_mm : font.ascent_mm;
    const auto descent = command.s52_text ? 0.0F : font.descent_mm;
    float baseline = command.offset_y_mm - ascent * scale;
    if (command.vertical_justification == 1) {
        baseline = command.offset_y_mm + descent * scale;
    } else if (command.vertical_justification == 2) {
        baseline = command.offset_y_mm + (descent - ascent) * scale / 2.0F;
    }
    auto world_scale = point.world_units_per_pixel;
    if (command.s52_text && world_scale == 0.0F) {
        // Keep the layout of synthetic labels when fitting a detail chart below
        // its compilation scale. At native zoom they retain their physical size.
        const auto metres_per_mm = number<float>(get(point, "PORTRAYAL_METRES_PER_MM")).value_or(0.0F);
        world_scale = -metres_per_mm / portrayal_pixels_per_mm;
    }
    bool drawn = false;
    for (const auto& glyph : glyphs) {
        if (!glyph.name.empty()) {
            drawn |= output.emit(glyph.name, point.x, point.y, {.priority = text_layer, .x = left,
                .y = baseline, .max_scale = max_scale, .scale = scale,
                .world_units_per_pixel = world_scale});
        }
        left += glyph.advance_mm;
    }
    return drawn;
}

void chart1_symbols(SymbolOutput& output, Rules& rules, const EncPoint& point, float max_scale, bool chart1,
                    bool inland) {
    const auto first = output.layers[text_layer].size();
    const auto unitIndex = number<std::size_t>(get(point, "S101_DEPTH_UNIT"));
    const auto unit = unitIndex && *unitIndex < soundingUnits.size() ? soundingUnits[*unitIndex] : SoundingUnit::any;
    bool drawn = false;
    bool drawn_symbol = false;
    bool has_info_symbol = false;
    for (const auto& command : parse_chart1_point_instructions(get(point, "SYMINS"),
                                                               get(point, "S101_TEXT").empty())) {
        if (!command.symbol.empty()) {
            has_info_symbol |= command.symbol == "INFORM01";
            const auto emitted = output.emit(command.symbol, point.x, point.y,
                                        {.priority = 24, .x = command.offset_x_mm, .y = command.offset_y_mm,
                                         .rotation_degrees = command.rotation_degrees, .max_scale = max_scale,
                                         .world_units_per_pixel = point.world_units_per_pixel});
            if (emitted) output.layers[24].back().soundingUnit = unit;
            drawn_symbol |= emitted;
        } else if (!command.text.empty()) {
            drawn |= label(output, point, command, max_scale);
        }
    }
    if (!drawn_symbol && virtual_aid_type(point)) {
        Placement placement{.max_scale = max_scale, .world_units_per_pixel = point.world_units_per_pixel};
        rules.point(point, "VirtualAISAidToNavigation", std::nullopt, 1, 0,
            [&](std::string_view list) {
                instructions(list, placement, max_scale, [&](auto symbol, const auto& options) {
                    drawn_symbol |= output.emit(symbol, point.x, point.y, options);
                }, [](auto, auto) {});
            }, [](auto, auto, auto, auto) {});
    }
    drawn |= drawn_symbol;
    if (chart1 && !has_info_symbol && (!get(point, "INFORM").empty() || !get(point, "NINFOM").empty() ||
                                      !get(point, "TXTDSC").empty())) {
        drawn |= output.emit("INFORM01", point.x, point.y,
                             {.priority = 24, .max_scale = max_scale,
                              .world_units_per_pixel = point.world_units_per_pixel});
    }
    if (!drawn && unit == SoundingUnit::any) {
        drawn = output.emit("NEWOBJ01", point.x, point.y,
                            {.priority = 24, .max_scale = max_scale,
                             .world_units_per_pixel = point.world_units_per_pixel});
    }
    // One source feature can supply a stack of labels such as a bridge's open
    // and closed clearances. Keep these rows together during decluttering.
    const bool feature_name = !chart1 && !get(point, "ENC_PLACE_NAME").empty();
    const auto feature_class = get(point, "ENC_PLACE_CLASS");
    const bool bridge_clearance = !chart1 && inland && !feature_name && feature_class == "BRIDGE";
    const auto order = chart1 ? LabelOrder::demonstration : feature_name ? feature_name_order(feature_class) :
        bridge_clearance ? LabelOrder::navigation : LabelOrder::other;
    for (auto i = first; i < output.layers[text_layer].size(); ++i) {
        output.layers[text_layer][i].soundingUnit = unit;
    }
    if (!chart1 || unit == SoundingUnit::any || unit == SoundingUnit::metres) {
        output.label_footprint(text_layer, first, order, 0.0F, feature_name || bridge_clearance);
    }
    output.stats.mapped_points += drawn ? 1U : 0U;
}

// S-65 Annex B §10.1.1 has no S-101 conversion for an area RECTRC. For
// S-57 inputs, retain its S-52 lookup using the corresponding catalogue artwork.
std::vector<std::string> recommended_track_area(const EncPoint& feature, bool plain_boundaries) {
    std::vector<std::string> commands{
        plain_boundaries ? "SimpleLineStyle:dash,0.32,CHGRD;LineInstruction:_simple_" :
                           "LineInstruction:NAVARE51"};
    const auto orientation = number<double>(get(feature, "ORIENT"));
    const auto traffic = number<int>(get(feature, "TRAFIC")).value_or(0);
    if (!orientation || *orientation < 0 || *orientation > 360 || traffic < 1 || traffic > 4) {
        commands.emplace_back("PointInstruction:RECDEF51");
        return commands;
    }

    const bool fixed_marks = number<int>(get(feature, "CATTRK")) == 1;
    const auto* glyph = traffic == 4 ? (fixed_marks ? "RECTRC56" : "RECTRC55") :
                                      (fixed_marks ? "RECTRC58" : "RECTRC57");
    commands.emplace_back("Rotation:PortrayalCRS," + std::to_string(*orientation) +
                          ";PointInstruction:" + glyph);
    auto degrees = std::to_string(std::lround(*orientation));
    degrees.insert(0, 3 - degrees.size(), '0');
    commands.emplace_back("LocalOffset:14.04,0;FontSize:10;TextAlignHorizontal:Start;FontColor:CHBLK");
    commands.emplace_back("TextInstruction:" + degrees + " deg");
    return commands;
}

} // namespace

std::unordered_map<std::string, std::string> compile_catalogue_rules(
    const std::unordered_map<std::string, std::string>& rules) {
    const auto state = new_lua_state();
    std::unordered_map<std::string, std::string> bytecode;
    bytecode.reserve(rules.size());
    for (const auto& [name, source] : rules) {
        bytecode.emplace(name, compile_rule(state.get(), source, name));
    }
    return bytecode;
}

VisibilityMetadata classifyPointVisibility(const EncPoint& point, float compilationScale, unsigned usageBand,
                                           bool inland) {
    return pointVisibility(point, compilationScale, usageBand, inland);
}

const char* s57FeatureType(const EncPoint& feature, int primitive) {
    if (feature.acronym == "M_COVR" || feature.acronym == "M_CSCL") return "DataCoverage";
    if (feature.acronym == "SOUNDG") return "Sounding";
    if (feature.acronym == "M_NSYS") return "NavigationalSystemOfMarks";
    if (primitive >= 2 && !(feature.acronym == "RECTRC" && primitive == 3)) {
        const auto mapping = std::ranges::find(geometry_codes, feature.acronym,
                                              &std::pair<std::string_view, const char*>::first);
        if (mapping != std::ranges::end(geometry_codes)) return mapping->second;
    }
    return feature_code(feature, primitive);
}

const Attribute* s57Attribute(std::string_view source) {
    const auto mapping = std::ranges::find(attributes, source, &Attribute::source);
    return mapping == std::ranges::end(attributes) ? nullptr : &*mapping;
}

const Attribute* s101Attribute(std::string_view target) {
    const auto mapping = std::ranges::find_if(attributes, [target](const auto& attribute) {
        return target == attribute.target;
    });
    return mapping == std::ranges::end(attributes) ? nullptr : &*mapping;
}

std::string_view s101FeatureAcronym(std::string_view type) {
    static constexpr std::pair<std::string_view, std::string_view> native_types[]{
        {"Sounding", "SOUNDG"}, {"DataCoverage", "M_COVR"}, {"NavigationalSystemOfMarks", "M_NSYS"},
        {"LightAllAround", "LIGHTS"}, {"LightSectored", "LIGHTS"}, {"LightAirObstruction", "LIGHTS"},
        {"LightFogDetector", "LIGHTS"}, {"EmergencyWreckMarkingBuoy", "BOYSPP"}, {"MooringBuoy", "MORFAC"},
        {"Landmark", "LNDMRK"}, {"WindTurbine", "LNDMRK"}, {"FoulGround", "OBSTRN"},
        {"RestrictedArea", "RESARE"}, {"RestrictedAreaNavigational", "RESARE"}, {"Seagrass", "WEDKLP"},
        {"SpanFixed", "BRIDGE"}, {"SpanOpening", "BRIDGE"}, {"Dolphin", "MORFAC"}, {"Bollard", "MORFAC"},
        {"Helipad", "RUNWAY"},
    };
    const auto alias = std::ranges::find(native_types, type, &std::pair<std::string_view, std::string_view>::first);
    if (alias != std::ranges::end(native_types)) return alias->second;
    using Mapping = std::span<const std::pair<std::string_view, const char*>>;
    for (const auto group : {Mapping(feature_codes), Mapping(geometry_codes)}) {
        const auto mapping = std::ranges::find_if(group, [type](const auto& code) { return type == code.second; });
        if (mapping != group.end()) return mapping->first;
    }
    return type;
}

int s101VerticalTechnique(int s57_value) {
    return vertical_technique(s57_value);
}

std::string catalogue_bytecode_tag() {
    return std::string(LUA_RELEASE) + " integer " + std::to_string(sizeof(lua_Integer)) + " number " +
           std::to_string(sizeof(lua_Number)) + " instruction " + std::to_string(sizeof(std::uint32_t));
}

bool catalogue_bytecode_current(const PreparedCatalogue& catalogue) {
    // The header names the release the program was built with, but the shared
    // library can be upgraded alone. Recompile one module as a canary.
    constexpr auto canary = "S100Scripting";
    const auto source = catalogue.rules.find(canary);
    const auto stored = catalogue.bytecode.find(canary);
    if (source == catalogue.rules.end() || stored == catalogue.bytecode.end()) {
        return false;
    }
    const auto state = new_lua_state();
    return compile_rule(state.get(), source->second, canary) == stored->second;
}

struct S101GeometryPortrayal::Implementation {
    Implementation(std::shared_ptr<const PreparedCatalogue> catalogue, const PortrayalSettings& settings)
        : rules(RulesPool::acquire(catalogue, settings)), plain_boundaries(settings.plain_boundaries) {}

    RulesPool::Lease rules;
    bool plain_boundaries;
    std::unordered_set<std::string> diagnosed;
};

S101GeometryPortrayal::S101GeometryPortrayal(std::shared_ptr<const PreparedCatalogue> catalogue,
                                           const PortrayalSettings& settings)
    : implementation_(std::make_unique<Implementation>(std::move(catalogue), settings)) {}

S101GeometryPortrayal::~S101GeometryPortrayal() = default;

void S101GeometryPortrayal::set_safety_contour(double depth) {
    implementation_->rules->set_safety_contour(depth);
}

std::vector<std::string> S101GeometryPortrayal::commands(const EncPoint& feature, int primitive,
                                                       std::optional<SoundingUnit> depthUnit, bool* usesDepth) {
    if (usesDepth) *usesDepth = false;
    const auto geometry_rule = std::ranges::find(geometry_codes, feature.acronym,
                                                &std::pair<std::string_view, const char*>::first);
    const auto* module = !feature.s101_type.empty() || geometry_rule == std::ranges::end(geometry_codes)
        ? feature_code(feature, primitive) : geometry_rule->second;
    if (feature.acronym == "RECTRC" && primitive == 3) {
        return recommended_track_area(feature, implementation_->plain_boundaries);
    }
    std::vector<std::string> output;
    if (!module) {
        return output;
    }
    const auto add_instruction = [&](std::string_view instruction) { output.emplace_back(instruction); };
    const auto add_text = [&](std::string_view label, int, bool, bool depth) {
        output.emplace_back((depth ? "DepthTextInstruction:" : "TextInstruction:") + std::string(label));
    };
    try {
        // S-65 §4.8.10 publishes clearance-bearing bridge stretches as spans.
        // The original bridge still supplies the name, while the span supplies
        // the clearance labels and linework for this source geometry.
        const char* span = nullptr;
        if (feature.acronym == "BRIDGE" && primitive != 1) {
            const bool horizontal = !get(feature, "HORCLR").empty();
            if (bridge_opens(feature)) {
                const auto open = std::ranges::find(feature.attributes, "VERCOP",
                                                       &std::pair<std::string, std::string>::first);
                if (horizontal || open != feature.attributes.end() || !get(feature, "VERCCL").empty()) {
                    span = "SpanOpening";
                }
            } else if (horizontal || !get(feature, "VERCLR").empty()) {
                span = "SpanFixed";
            }
        }
        if (span && !get(feature, "OBJNAM").empty()) {
            implementation_->rules->point(feature, module, std::nullopt, primitive, 0,
                [&](std::string_view instruction) {
                    if (instruction.starts_with("LocalOffset:")) {
                        add_instruction(instruction);
                    }
                }, add_text);
        }
        const bool emittedDepth = implementation_->rules->point(feature, span ? span : module, std::nullopt,
            primitive, 0, add_instruction, add_text, nullptr, {}, depthUnit);
        if (usesDepth) *usesDepth = emittedDepth;
    } catch (const std::runtime_error& error) {
        if (implementation_->diagnosed.insert(module).second) {
            std::clog << "S-101 geometry rule " << module << ": " << error.what() << '\n';
        }
        output.clear();
    }
    return output;
}

namespace {

struct PointName {
    std::string text;
    bool visible{true};
};

using PointNames = std::unordered_map<const EncPoint*, PointName>;

PointNames point_names(std::span<const EncPoint> points) {
    PointNames names;
    std::map<std::pair<std::uint64_t, std::string_view>, const EncPoint*> colocated_names;
    constexpr std::array geographic{
        "ACHARE"sv, "ACHBRT"sv, "BERTHS"sv, "BRIDGE"sv, "BUAARE"sv, "LNDARE"sv, "LNDRGN"sv, "SEAARE"sv,
    };
    const auto visibility = [](const EncPoint& point) {
        const auto scale = number<float>(get(point, "SCAMIN")).value_or(0.0F);
        return std::pair(scale > 0.0F ? scale : std::numeric_limits<float>::infinity(),
                         point.acronym != "LIGHTS");
    };
    for (const auto& point : points) {
        if (point.motif || number<int>(get(point, "PRIM")).value_or(1) != 1) continue;
        const auto area_name = get(point, "ENC_PLACE_NAME");
        const bool light = point.acronym == "LIGHTS";
        const bool landmark = point.acronym == "LNDMRK";
        const bool beacon = point.acronym.starts_with("BCN");
        bool light_building = false;
        if (point.acronym == "BUISGL") {
            // S-57 FUNCTN=33 identifies a building that serves as a light structure.
            const auto functions = integer_list(get(point, "FUNCTN"));
            light_building = std::ranges::find(functions, 33) != functions.end();
        }
        const bool light_site = light || landmark || beacon || light_building;
        if (area_name.empty() && !light_site && std::ranges::find(geographic, point.acronym) == geographic.end()) {
            continue;
        }
        auto name = area_name.empty() ? encoded_feature_name(get(point, "OBJNAM"), get(point, "NOBJNM")) :
                                       std::string(area_name);
        if (name.empty()) continue;
        const auto item = names.emplace(&point, PointName{std::move(name)}).first;
        // Coincident named records may describe the same navigation aid or area.
        // Keep the widest encoded visibility, preferring a structure to its light on a tie.
        const auto [other, inserted] = colocated_names.try_emplace(
            std::pair(position_key(point), std::string_view{item->second.text}), &point);
        if (inserted) continue;
        if (visibility(point) > visibility(*other->second)) {
            names.at(other->second).visible = false;
            other->second = &point;
        } else {
            item->second.visible = false;
        }
    }
    return names;
}

} // namespace

ChartOnePlacement placeChartOneLabel(const ChartOneLabel& source, float compilationScale,
                                    const std::function<bool(ChartBounds)>& overlaps) {
    LabelFootprint label{};
    label.pixels = source.pixels;
    label.x = static_cast<float>(source.anchor.x);
    label.y = static_cast<float>(source.anchor.y);
    label.world_units_per_pixel = source.worldUnitsPerPixel;
    label.max_scale = std::max(compilationScale, 1000.0F);
    label.movable = source.movable;
    label.light.flare = source.lightFlare;
    if (source.lightRayEnd) label.light.ray_end = PlanePoint{source.lightRayEnd->x, source.lightRayEnd->y};
    const auto shift = shiftChartOneLabel(label, [&] { return overlaps(label_bounds(label, label.max_scale)); });
    return {label_bounds(label, label.max_scale), shift};
}

MappingStats portray(EncScene& scene, const PortrayalAtlas& atlas,
                     std::vector<SymbolInstance>& symbols, const PortrayalSettings& settings, bool chart1,
                     bool runtimeLayers, std::vector<std::uint64_t>* triangleSources,
                     TopmarkResolution topmarkResolution, const ChartOneLabelOutput* chartOneLabels) {
    const auto lease = RulesPool::acquire(prepared_for(atlas), settings);
    auto& rules = *lease;
    SymbolOutput output{atlas, {}, {}, {}};
    const bool visibility_layout = runtimeLayers && !chart1;
    std::optional<TopmarkAssociations> topmarks;
    if (topmarkResolution == TopmarkResolution::resolveInScene) topmarks.emplace(scene.points);
    const auto light_sectors = sector_groups(scene.points);
    const auto names = chart1 ? PointNames{} : point_names(scene.points);
    const auto emit_name = [&](const EncPoint& point, float max_scale, PointNames::const_iterator named_point) {
        if (named_point == names.end() || !named_point->second.visible) return false;
        const auto first = output.layers[text_layer].size();
        Chart1PointInstruction command{};
        command.text = named_point->second.text;
        command.offset_x_mm = 3.51F;
        command.offset_y_mm = 3.51F;
        command.horizontal_justification = 3;
        command.vertical_justification = 2;
        const auto primary = output.visibility;
        if (visibility_layout) output.visibility = annotationVisibility(primary, false, true);
        const bool drawn = label(output, point, command, max_scale);
        output.visibility = primary;
        output.label_footprint(text_layer, first, feature_name_order(point.acronym), -24.0F, true);
        return drawn;
    };
    std::unordered_map<std::uint64_t, LightLocation> light_locations;
    std::unordered_map<std::string_view, const EncPoint*> structures;
    for (const auto& point : scene.points) {
        if (point.acronym == "LIGHTS") {
            light_locations[position_key(point)].add(point);
        }
        if (visibility_layout && !point.motif && (buoy_or_beacon(point) || point.acronym == "LNDMRK" ||
            point.acronym == "BUISGL" || point.acronym == "LITVES" || point.acronym == "LIGHTS")) {
            const auto source = get(point, "LNAM");
            if (!source.empty()) structures.try_emplace(source, &point);
        }
    }
    const auto support = [&](const EncPoint& point) -> const EncPoint* {
        const auto found = structures.find(get(point, "PORTRAYAL_ASSOCIATED_SUPPORT"));
        return found != structures.end() && position_key(point) == position_key(*found->second) ? found->second : nullptr;
    };
    std::unordered_map<const EncPoint*, SemanticLimit> lightPromotions;
    if (!structures.empty() && !scene.inland) {
        for (const auto& point : scene.points) {
            if (point.acronym != "LIGHTS") continue;
            const auto* structure = support(point);
            if (!structure || (structure->acronym != "LNDMRK" && structure->acronym != "BUISGL" &&
                structure->acronym != "LITVES")) continue;
            auto limit = classify(point, scene.usage_band, scene.inland);
            if (limit.type != VisibilityClass::landfall && limit.type != VisibilityClass::offshoreAid) continue;
            if (hasCategory(point, "CATLIT", {10})) continue; // Subsidiary light.
            if (nominalRange(point) >= 20 &&
                number<int>(get(point, "LITCHR")).value_or(0) != 12) limit = {VisibilityClass::landfall, 500, 32};
            const auto [other, inserted] = lightPromotions.try_emplace(structure, limit);
            if (!inserted && other->second.metresPerPixel < limit.metresPerPixel) other->second = limit;
        }
    }

    for (const auto& sounding : scene.soundings) {
        output.source_record = sounding.source_record;
        output.sourceOrder = sounding.sourceOrder;
        const auto legacyScale = std::isfinite(sounding.max_scale) && sounding.max_scale >= 1 &&
            sounding.max_scale < static_cast<float>(catalogueScaleInfinity)
            ? static_cast<std::uint32_t>(sounding.max_scale) : 0U;
        const auto scale = sounding.sourceScale > 0 ? sounding.sourceScale : legacyScale;
        const SemanticLimit soundingLimit{VisibilityClass::sounding, scene.inland ? 20.F : 100.F, 8};
        if (visibility_layout) {
            output.visibility = {
                .feature = stableIdentity({}, "SOUNDG", sounding.x, sounding.y, sounding.source_record),
                .sourceScale = scale, .fallbackMpp = soundingLimit.metresPerPixel,
                .compilationMpp = compilationLimit(scene.compilation_scale, soundingLimit, scene.inland),
                .category = VisibilityClass::sounding,
                .source = scale == 0 ? ScaleSource::none : (sounding.native_s101 ? ScaleSource::s101 : ScaleSource::s57),
                .isolatedSounding = sounding.shoalerThanDepthArea,
            };
        }
        for (const auto unit : soundingUnits) {
            if (unit != SoundingUnit::metres && !runtimeLayers) break;
            auto& layer = output.layers[sounding_layer];
            const auto first = layer.size();
            rules.sounding(sounding, unit, [&](auto symbol, float offset) {
                if (output.emit(symbol, sounding.x, sounding.y,
                                {.priority = sounding_layer, .x = offset, .max_scale = sounding.max_scale,
                                 .world_units_per_pixel = sounding.world_units_per_pixel})) {
                    layer.back().layer = ChartLayer::soundings;
                    layer.back().soundingUnit = unit;
                    layer.back().sounding_depth = sounding.depth;
                }
            });
            if (!chart1 || unit == SoundingUnit::metres) {
                output.label_footprint(sounding_layer, first, LabelOrder::sounding, sounding.depth, false);
            }
            if (unit == SoundingUnit::metres && first < layer.size()) ++output.stats.sounding_labels;
        }
    }

    std::unordered_set<std::string> diagnostic_rules;
    struct SignalCaption {
        const EncPoint* point;
        float max_scale;
        std::string text;
    };
    std::vector<SignalCaption> paper_signals;
    const auto trackTriangles = [&] {
        if (triangleSources) triangleSources->resize(scene.triangles.size() / 3, output.sourceOrder);
    };
    for (const auto& point : scene.points) {
        trackTriangles();
        output.source_record = point.source_record;
        output.sourceOrder = point.sourceOrder;
        output.visibility = {};
        rules.set_safety_contour(point.safety_contour >= 0 ? point.safety_contour : settings.safety_contour);
        if (point.motif) {
            output.emit_motif(point);
            continue;
        }
        if (visibility_layout) {
            output.visibility = pointVisibility(point, scene.compilation_scale, scene.usage_band, scene.inland);
            if (const auto* structure = support(point)) output.visibility.parent = pointIdentity(*structure);
            const auto promotion = lightPromotions.find(&point);
            const auto equipment = support(point);
            const auto linkedPromotion = equipment ? lightPromotions.find(equipment) : lightPromotions.end();
            const bool wideLight = point.acronym == "LIGHTS" && !hasCategory(point, "CATLIT", {10}) &&
                nominalRange(point) >= 20 &&
                number<int>(get(point, "LITCHR")).value_or(0) != 12 &&
                output.visibility.category == VisibilityClass::offshoreAid;
            const auto rank = promotion != lightPromotions.end() ? promotion :
                (wideLight ? linkedPromotion : lightPromotions.end());
            if (rank != lightPromotions.end() && rank->second.metresPerPixel > output.visibility.fallbackMpp) {
                output.visibility.category = rank->second.type;
                output.visibility.fallbackMpp = rank->second.metresPerPixel;
                output.visibility.compilationMpp = compilationLimit(scene.compilation_scale, rank->second, scene.inland);
            }
        }
        const auto max_scale = visibility_layout ? drawingScale(output.visibility) :
            std::max(0.0F, number<float>(get(point, "SCAMIN")).value_or(0));
        const auto named_point = names.find(&point);
        if (point.acronym == "NEWOBJ") {
            if (named_point != names.end() && !named_point->second.visible) continue;
            chart1_symbols(output, rules, point, max_scale, chart1, scene.inland);
            continue;
        }
        if (point.acronym == "NOTMRK") {
            // Paint prohibitions above other co-located notices.
            constexpr std::pair<std::string_view, int> notices[]{
                {"NOTMRK01", 12},                         // Prohibition
                {"NOTMRK02", 11}, {"NOTMRK02", 11},       // Regulation and restriction
                {"NOTMRK03", 10}, {"NOTMRK03", 10},       // Recommendation and information
            };
            const auto function = number<unsigned>(get(point, "fnctnm")).value_or(0);
            if (function < 1 || function > std::size(notices)) {
                ++output.stats.unsupported_points;
                continue;
            }
            const auto [symbol, priority] = notices[function - 1];
            if (output.emit(symbol, point.x, point.y, {.priority = priority, .max_scale = max_scale,
                            .world_units_per_pixel = point.world_units_per_pixel})) {
                if (point.world_units_per_pixel <= 0) {
                    output.mark(static_cast<std::size_t>(priority), ++output.next_group, LayoutKind::aid);
                }
                ++output.stats.mapped_points;
            }
            continue;
        }
        if (point.acronym == "T_HMON") {
            // S-101 leaves harmonic tide data to other products. Keep the S-52
            // Chart 1 station depiction using its same-named catalogue SVG.
            output.stats.mapped_points += output.emit("TIDEHT01", point.x, point.y,
                {.priority = 4, .max_scale = max_scale, .world_units_per_pixel = point.world_units_per_pixel});
            continue;
        }
        const auto* rule = feature_code(point);
        if (!rule) {
            output.stats.mapped_points += emit_name(point, max_scale, named_point);
            ++output.stats.unsupported_points;
            continue;
        }
        if ((topmarks ? topmarks->attached(point) : point.attachedTopmark) ||
            (visibility_layout && point.acronym == "TOPMAR")) {
            continue;
        }
        const auto* attachedTopmark = topmarks ? topmarks->mark(point) : nullptr;
        auto topmark = point.resolvedTopmark;
        if (attachedTopmark) topmark.emplace(number<int>(get(*attachedTopmark, "TOPSHP")).value_or(0));
        const auto topmarkRecord = attachedTopmark ? attachedTopmark->source_record : point.resolvedTopmarkRecord;
        const auto topmarkScale = attachedTopmark ? visibilityDenominator(get(*attachedTopmark, "SCAMIN")) :
                                                    point.resolvedTopmarkScale;
        const auto topmarkIdentity = attachedTopmark ? pointIdentity(*attachedTopmark) :
            stableIdentity({}, "TOPMAR", point.x, point.y, topmarkRecord);
        const bool light = point.acronym == "LIGHTS";
        std::span<const EncPoint* const> additional_sectors;
        if (light) {
            const auto group = light_sectors.find(sector_key(point));
            // Interactive picking needs each arc or ray to retain its source
            // record. PDF export can group linked sectors into one caption.
            if (group != light_sectors.end() &&
                (!runtimeLayers || std::ranges::none_of(group->second, [](const auto* sector) {
                    return sector->source_record != 0;
                })) &&
                std::ranges::find(group->second, &point) != group->second.end()) {
                if (group->second.front() != &point) {
                    emit_name(point, max_scale, named_point);
                    continue;
                }
                additional_sectors = std::span(group->second).subspan(1);
            }
        }
        auto* location = light ? &light_locations.at(position_key(point)) : nullptr;
        const auto* colocated_light = location ? location->neighbor(point) : nullptr;
        const auto firstRun = scene.pointRuns.size();
        PointGeometry geometry(point, atlas, scene, light, visibility_layout);
        std::optional<ChartBounds> directional_flare;
        Placement placement{.max_scale = max_scale, .world_units_per_pixel = point.world_units_per_pixel};
        bool symbol_drawn = false;
        bool primary_drawn = false;
        std::optional<VisibilityController> lightController;
        bool label_drawn = false;
        bool name_drawn = false;
        std::string signal_caption;
        if (settings.paper_annotations) {
            if (point.acronym == "FOGSIG") signal_caption = paper_fog_caption(point);
            if (point.acronym == "RTPBCN") signal_caption = paper_racon_caption(point);
        }
        const auto mark_group = ++output.next_group;
        const auto topmark_group = visibility_layout && topmark ? ++output.next_group : mark_group;
        const auto primary = output.visibility;
        const auto mark_kind = markKind(primary.category);
        const bool depthVariants = runtimeLayers;
        auto unit = depthVariants ? SoundingUnit::metres : SoundingUnit::any;
        const auto alternateUnit = [&] { return unit != SoundingUnit::any && unit != SoundingUnit::metres; };
        const auto emit = [&](std::string_view list) {
            instructions(list, placement, max_scale, [&](auto symbol, auto options) {
                const bool depth = isDepthPortrayalSymbol(symbol);
                if (alternateUnit() && !depth) return;
                const bool attached = topmark && symbol.starts_with("TOPMAR");
                if (attached) {
                    output.source_record = topmarkRecord;
                }
                if (visibility_layout) {
                    output.visibility = instructionVisibility(primary, options);
                    if (attached) {
                        output.visibility.feature = topmarkIdentity;
                        output.visibility.parent = primary.feature;
                        output.visibility.sourceScale = topmarkScale;
                        output.visibility.source = topmarkScale == 0 ? ScaleSource::none :
                            (point.native_s101 ? ScaleSource::s101 : ScaleSource::s57);
                    }
                    options.max_scale = drawingScale(output.visibility);
                }
                const bool drawn = output.emit(symbol, point.x, point.y, options);
                if (drawn && visibility_layout && light && !alternateUnit() && symbol != "INFORM01" && !lightController) {
                    lightController = VisibilityController{{point.x, point.y}, output.visibility};
                }
                output.visibility = primary;
                output.source_record = point.source_record;
                if (drawn && depth) output.layers[options.priority].back().soundingUnit = unit;
                if (drawn && (visibility_layout || point.world_units_per_pixel <= 0)) {
                    output.mark(static_cast<std::size_t>(options.priority), attached ? topmark_group : mark_group, mark_kind);
                }
                primary_drawn |= drawn && symbol != "INFORM01";
                symbol_drawn |= drawn;
                if (chart1 && drawn && geometry.geographic_ray_end() &&
                    (symbol.starts_with("LIGHTS") || symbol == "LITDEF11")) {
                    directional_flare = rotated_symbol_bounds(output.layers[options.priority].back());
                }
            }, [&](auto operation, auto argument) {
                if (!alternateUnit()) {
                    const auto visibility = instructionVisibility(primary, placement);
                    symbol_drawn |= geometry.instruction(operation, argument,
                        visibility_layout ? drawingScale(visibility) : placement.max_scale, visibility);
                }
            });
        };
        const auto text = [&](std::string_view content, int priority, bool light_description, bool depth) {
            if (alternateUnit() && !depth) return;
            if (!signal_caption.empty() && point.acronym == "FOGSIG" && content == "(man)") return;
            std::string rendered_name;
            bool feature_name = false;
            if (!depth && !light_description && named_point != names.end()) {
                rendered_name = encoded_feature_name(content);
                const auto& name = named_point->second.text;
                const bool berth = point.acronym == "ACHBRT" || point.acronym == "BERTHS";
                const auto prefix = berth ? "Nr "sv : point.acronym.starts_with("BCN") ? "bn "sv : ""sv;
                feature_name = rendered_name == name ||
                    (!prefix.empty() && rendered_name.starts_with(prefix) &&
                     std::string_view(rendered_name).substr(prefix.size()) == name);
                if (feature_name && (!named_point->second.visible || name_drawn)) return;
            }
            const auto first = output.layers[text_layer].size();
            Chart1PointInstruction command{};
            command.text = feature_name ? std::string_view(rendered_name) : content;
            command.offset_x_mm = placement.x;
            auto vertical_offset = placement.text_vertical_offset;
            if (light_description && !chart1 && vertical_offset != 0.0F) {
                // Preserve the catalogue's row order with enough room for our
                // font atlas and the geographic label collision padding.
                const auto& font = chart1_font_metrics();
                const float text_height = (font.ascent_mm + font.descent_mm) *
                                          placement.font_mm / chart1_reference_text_mm;
                const float row_height = text_height + 2.0F * label_gap / portrayal_pixels_per_mm;
                vertical_offset *= std::max(1.0F, row_height / chart1_reference_text_mm);
            }
            command.offset_y_mm = placement.y + vertical_offset;
            command.horizontal_justification = placement.text_horizontal;
            command.vertical_justification = placement.text_vertical;
            command.text_body_mm = placement.font_mm;
            command.magenta = placement.magenta_text;
            const bool inland_chainage = scene.inland && point.acronym == "DISMAR";
            const auto order = feature_name ? feature_name_order(point.acronym) :
                               light || inland_chainage ? LabelOrder::navigation : LabelOrder::other;
            if (visibility_layout) {
                output.visibility = annotationVisibility(instructionVisibility(primary, placement), light_description,
                                                          feature_name);
            }
            const auto labelScale = visibility_layout ? drawingScale(output.visibility) :
                (feature_name ? max_scale : placement.max_scale);
            const bool drawn = label(output, point, command, labelScale);
            output.visibility = primary;
            if (depth) {
                for (auto i = first; i < output.layers[text_layer].size(); ++i) {
                    output.layers[text_layer][i].soundingUnit = unit;
                }
            }
            if (feature_name) {
                name_drawn |= drawn;
            } else {
                label_drawn |= drawn;
            }
            const auto obstacles = light_description ? LightLabelObstacles{geometry.geographic_ray_end(),
                                                                            directional_flare}
                                                     : LightLabelObstacles{};
            const bool movable = feature_name || light_description || inland_chainage ||
                                 (chart1 && point.acronym == "DISMAR");
            if (!chart1 || !alternateUnit()) {
                output.label_footprint(text_layer, first, order, -static_cast<float>(priority), movable, obstacles);
            }
            if (location && light_description && drawn) {
                ++location->descriptions;
            }
        };
        try {
            const auto primitive = point.acronym == "RESARE" || point.acronym == "SWPARE" ? 3 : 1;
            const bool hasDepth = rules.point(point, rule, topmark, primitive, location ? location->descriptions : 0,
                emit, text, colocated_light, additional_sectors, depthVariants ? std::optional{unit} : std::nullopt);
            if (hasDepth) {
                for (const auto alternate : {SoundingUnit::feet, SoundingUnit::fathoms}) {
                    unit = alternate;
                    placement = {.max_scale = max_scale, .world_units_per_pixel = point.world_units_per_pixel};
                    rules.point(point, rule, topmark, primitive, 0, emit, text, colocated_light, additional_sectors, unit);
                }
                unit = SoundingUnit::metres;
            }
            if (light && (!symbol_drawn || (visibility_layout && !primary_drawn))) {
                // Geometric sectors and rings follow a bounded primary flare
                // through collision layout. The flare retains the true anchor.
                EncPoint flare = point;
                std::erase_if(flare.attributes, [](const auto& item) { return item.first == "VALNMR"; });
                placement = {.max_scale = max_scale, .world_units_per_pixel = point.world_units_per_pixel};
                rules.point(flare, "LightAllAround", std::nullopt, 1, location->descriptions,
                            emit, [&](std::string_view label, int priority, bool description, bool depth) {
                                if (!label_drawn) {
                                    text(label, priority, description, depth);
                                }
                            }, colocated_light);
            }
        } catch (const std::runtime_error& error) {
            ++output.stats.rule_errors;
            if (diagnostic_rules.insert(rule).second) {
                std::clog << "S-101 rule " << rule << ": " << error.what() << '\n';
            }
            if (!symbol_drawn && !label_drawn && !name_drawn) {
                output.emit(missing_symbol, point.x, point.y,
                            {.max_scale = max_scale, .world_units_per_pixel = point.world_units_per_pixel}, false);
            }
        }
        if (!name_drawn) name_drawn = emit_name(point, max_scale, named_point);
        if (lightController) {
            for (auto i = firstRun; i < scene.pointRuns.size(); ++i) scene.pointRuns[i].controller = *lightController;
        }
        if (symbol_drawn || label_drawn || name_drawn || !signal_caption.empty()) {
            output.stats.mapped_points += 1 + additional_sectors.size();
        }
        if (!signal_caption.empty()) paper_signals.push_back({&point, max_scale, std::move(signal_caption)});
    }
    trackTriangles();

    // Treat co-located equipment captions as one decluttering footprint so
    // each encoded horn, whistle or Racon remains visible in the printed stack.
    const auto signal_key = [](const SignalCaption& caption) {
        return std::tuple(position_key(*caption.point), caption.max_scale, caption.point->world_units_per_pixel);
    };
    std::ranges::stable_sort(paper_signals, {}, signal_key);
    constexpr float text_size = 2.4F;
    const auto& metrics = chart1_font_metrics();
    const float row_pitch = (metrics.ascent_mm + metrics.descent_mm) * text_size / chart1_reference_text_mm +
                            2 * label_gap / portrayal_pixels_per_mm;
    for (auto signal = paper_signals.begin(); signal != paper_signals.end();) {
        const auto position = position_key(*signal->point);
        output.sourceOrder = signal->point->sourceOrder;
        float y = -5;
        while (signal != paper_signals.end() && position_key(*signal->point) == position) {
            const auto key = signal_key(*signal);
            const auto first = output.layers[text_layer].size();
            do {
                output.source_record = signal->point->source_record;
                Chart1PointInstruction caption{};
                caption.text = signal->text;
                caption.offset_x_mm = 4;
                caption.offset_y_mm = y;
                caption.text_body_mm = text_size;
                label(output, *signal->point, caption, signal->max_scale);
                y -= row_pitch;
                ++signal;
            } while (signal != paper_signals.end() && signal_key(*signal) == key);
            output.label_footprint(text_layer, first, LabelOrder::other, 0, true, {}, true);
        }
    }

    if (chart1 && chartOneLabels) {
        std::array<std::size_t, std::tuple_size_v<decltype(output.layers)>> starts{};
        auto end = symbols.size();
        for (std::size_t i = 0; i < starts.size(); ++i) {
            starts[i] = end;
            end += output.layers[i].size();
        }
        auto& ids = chartOneLabels->ids;
        ids.resize(end);
        for (const auto& label : output.labels) {
            const auto ray = label.light.ray_end;
            auto& layer = output.layers[label.layer];
            // Paper captions are appended after regular labels in geographic
            // anchor order. Ordinary labels retain their source order.
            const auto order = label.paperCaption ? position_key(label.x, label.y) : layer[label.first].sourceOrder;
            const auto id = chartOneLabels->save({
                .pixels = label.pixels, .anchor = {label.x, label.y},
                .worldUnitsPerPixel = label.world_units_per_pixel,
                .lightRayEnd = ray ? std::optional(Point{ray->x, ray->y}) : std::nullopt,
                .lightFlare = label.light.flare, .sourceOrder = order,
                .rank = label.rank, .order = static_cast<std::uint8_t>(label.order), .movable = label.movable,
                .paperCaption = label.paperCaption,
            });
            const auto start = ids.begin() + starts[label.layer];
            std::fill(start + label.first, start + label.last, id);
        }
    } else if (runtimeLayers && !chart1) {
        output.prepare_view_labels();
    } else {
        layout_labels(output, scene.compilation_scale, chart1);
    }
    // The mesh may page in a sector without its offscreen point tiles. Retain
    // the emitted support's own scale and portrayal rules with the light.
    std::map<std::pair<std::uint64_t, std::uint64_t>, VisibilityMetadata> sectorSupports;
    for (const auto& run : scene.pointRuns) {
        const auto& controller = run.controller;
        if (controller.visibility.parent && controller.visibility.parent != controller.visibility.feature) {
            sectorSupports.try_emplace({controller.visibility.parent,
                position_key(static_cast<float>(controller.anchor.x), static_cast<float>(controller.anchor.y))});
        }
    }
    if (!sectorSupports.empty()) {
        for (const auto& layer : output.layers) {
            for (const auto& symbol : layer) {
                const auto& visibility = symbol.visibility;
                if (symbol.layer != ChartLayer::symbols ||
                    (symbol.layout_kind != LayoutKind::aid && symbol.layout_kind != LayoutKind::symbol) ||
                    (visibility.parent && visibility.parent != visibility.feature)) continue;
                const auto found = sectorSupports.find({visibility.feature, position_key(symbol.x, symbol.y)});
                if (found != sectorSupports.end() && !found->second.feature) found->second = visibility;
            }
        }
        for (auto& run : scene.pointRuns) {
            auto& controller = run.controller;
            if (!controller.visibility.parent) continue;
            const auto found = sectorSupports.find({controller.visibility.parent,
                position_key(static_cast<float>(controller.anchor.x), static_cast<float>(controller.anchor.y))});
            if (found != sectorSupports.end()) controller.support = found->second;
        }
    }
    std::size_t count = 0;
    for (const auto& layer : output.layers) {
        count += layer.size();
    }
    symbols.reserve(symbols.size() + count);
    for (const auto& layer : output.layers) {
        symbols.insert(symbols.end(), layer.begin(), layer.end());
    }
    return output.stats;
}

} // namespace chart
