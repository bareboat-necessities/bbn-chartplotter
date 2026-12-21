/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "portrayal/points/detail.hpp"

namespace chart {

namespace point_detail {
namespace {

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

} // namespace


std::string lua_error_text(lua_State* state) {
    const auto* error = lua_tostring(state, -1);
    return error ? error : "Lua returned a non-text error";
}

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

void push_scaled(lua_State* state, double value, int digits) {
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
    if (point.s101_type == "MooringArea") {
        set_list(state, feature, "categoryOfMooringArea", integer_list(get(point, "categoryOfMooringArea")));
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

Rules::Rules(std::shared_ptr<const PreparedCatalogue> catalogue, const PortrayalSettings& settings)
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

void Rules::configure(const PortrayalSettings& settings) {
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

void Rules::set_safety_contour(double depth) {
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

Rules::SoundingSymbols Rules::evaluate_sounding(const SoundingKey& key) {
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

void Rules::load_module(const std::string& name) {
    if (loaded_.contains(name)) {
        return;
    }
    auto* state = state_.get();
    lua_getglobal(state, "require");
    lua_pushlstring(state, name.data(), name.size());
    call(state, 1, 0);
    loaded_.insert(name);
}

auto RulesPool::acquire(const std::shared_ptr<const PreparedCatalogue>& catalogue,
                     const PortrayalSettings& settings) -> Lease {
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

void RulesPool::release(std::unique_ptr<Rules> rules) {
    const std::scoped_lock lock(mutex_);
    const auto limit = std::max<std::size_t>(4, 2 * std::thread::hardware_concurrency());
    if (idle_.size() < limit) {
        idle_.push_back(std::move(rules));
    }
}

std::shared_ptr<const PreparedCatalogue> prepared_for(const PortrayalAtlas& atlas) {
    return atlas.prepared ? atlas.prepared : prepared_catalogue(atlas.catalogue);
}

} // namespace point_detail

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

} // namespace chart
