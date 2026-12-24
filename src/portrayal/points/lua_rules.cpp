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
-- The records that an association of an S-101 feature names.
local function associations(feature, name, role, code)
    local found = {}
    for _, record in ipairs(feature['@' .. name] or {}) do
        record.Code = record._code
        if (not role or role == '' or record._role == role) and (not code or record.Code == code) then
            found[#found + 1] = record
        end
    end
    return found
end
local function association(...) return associations(...)[1] end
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
    GetFeatureAssociations = associations,
    GetInformationAssociations = associations,
    GetFeatureAssociation = association,
    GetInformationAssociation = association,
}
-- The host has already chosen the name to display.
function GetFeatureName(feature)
    feature._nameRead = true
    return feature._name
end

-- The first text in the mariner's language, then in English, then in any.
function GetInformationText(record, context)
    local english, first
    for _, item in ipairs(record.information or {}) do
        if item.text and item.text ~= '' then
            if item.language == context.PreferredLanguage then return item.text end
            if item.language == 'eng' then english = english or item.text end
            first = first or item.text
        end
    end
    return english or first
end

-- Text that an S-101 producer placed. This follows AddTextInstruction in the
-- catalogue's PortrayalModel.lua and its TextPlacement rule, which need a host
-- that keeps all features. The kinds are a name, characteristics and a light.
local function placeText(placements, item, output, nameRead)
    local kind = item[3] and 3 or 2
    if kind == 2 and nameRead and not placements.named then
        kind, placements.named = 1, true
    end
    local target
    for _, candidate in ipairs(placements) do
        if contains(kind == 1 and 1 or 2, candidate.textType or {}) then
            target = candidate
            break
        end
    end
    if not target and kind == 1 then target = placements[1] end
    if not target then return false end
    -- Keep the font that the rule has chosen so far.
    local font = {}
    for _, instruction in ipairs(output) do
        if type(instruction) == 'string' then
            for verb, value in instruction:gmatch('(Font%a+):([^;]+)') do font[verb] = value end
        end
    end
    local texts = rawget(target, kind) or {}
    texts[#texts + 1] = {item, 'FontSize:' .. (font.FontSize or 10) .. ';FontColor:' .. (font.FontColor or 'CHBLK')}
    rawset(target, kind, texts)
    return true
end

local function emitPlacedText(placements, output)
    for _, placement in ipairs(placements) do
        local length, bearing = placement.textOffsetDistance or 0, placement.textOffsetBearing or 0
        local rotation, horizontal, vertical = 0, 'Center', 'Center'
        if placement.textRotation then
            -- The text runs along the bearing and stays upright.
            rotation, horizontal = bearing - 90, 'Start'
            if bearing > 180 then rotation, horizontal = bearing - 270, 'End' end
        elseif length ~= 0 then
            horizontal = bearing >= 5 and bearing < 175 and 'Start' or bearing >= 185 and bearing < 355 and 'End' or 'Center'
            vertical = (bearing < 85 or bearing >= 275) and 'Bottom' or bearing >= 95 and bearing < 265 and 'Top' or 'Center'
        end
        local state = ('TextPlacement:%s,%s,%d;LocalOffset:%.3f,%.3f;TextAlignHorizontal:%s;TextAlignVertical:%s;ScaleMinimum:%d')
            :format(placement._x, placement._y, rotation, length * math.sin(math.rad(bearing)),
                    length * math.cos(math.rad(bearing)), horizontal, vertical, placement.scaleMinimum or 0)
        local row = tonumber(placement._rows) or 0
        for kind = 1, 3 do
            for _, text in ipairs(rawget(placement, kind) or {}) do
                output[#output + 1] = state .. ';TextVerticalOffset:' .. row * -3.51 .. ';' .. text[2]
                output[#output + 1] = text[1]
                row = row + 1
            end
        end
    end
end

function ChartViewerRun(rule, feature, context, colocatedText, dateHighlight)
    local native = rawget(feature, '_native')
    -- S-100 Part 9a starts text here. Charts with S-57 names keep their centred labels.
    local output = {native and 'LocalOffset:0,0;TextAlignHorizontal:Start;TextAlignVertical:Bottom' or nil}
    local placements = native and associations(feature, 'TextAssociation') or {}
    local portrayal = {
        DrawingInstructions = output,
        AddInstructions = function(_, value) output[#output + 1] = value end,
        AddTextInstruction = function(self, text, textGroup, textPriority, featureGroup, priority, lightDescription)
            if feature.Code == 'SeabedArea' and textGroup == 25 then
                text = feature._seabedLabel or text
            end
            if text and #text > 0 then
                local caption, depths = text:gsub('\1', '')
                local item = {caption, textPriority or 23, lightDescription or false, depths > 0}
                if not placements[1] or not placeText(placements, item, output, rawget(feature, '_nameRead')) then
                    output[#output + 1] = item
                end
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
    -- An S-101 producer states which names to draw. Others follow the needs of the chart.
    if (context.ChartOne or native) and viewingGroup and not rawget(feature, '_nameRead') then
        local name = GetFeatureName(feature)
        local dredged = feature.Code == 'DredgedArea'
        if name and not (dredged and string.lower(name) == 'dredged area') then
            local offset = dredged and '-7.02' or '-3.51'
            portrayal:AddInstructions('TextAlignHorizontal:Center;TextAlignVertical:Top;LocalOffset:0,' .. offset .. ';FontColor:CHBLK')
            portrayal:AddTextInstruction(name)
        end
    end
    if context.ChartOne and viewingGroup then
        ProcessNauticalInformation(feature, portrayal, context, viewingGroup)
        if dateHighlight then AddDateDependentSymbol(feature, portrayal, context, viewingGroup) end
    end
    if placements[1] then emitPlacedText(placements, output) end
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

return pointMethods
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

namespace {

// Leaves the catalogue's decimal constructor and its arguments on the stack.
void prepare_scaled(lua_State* state, double value, int digits) {
    constexpr int factors[]{1, 10, 100, 1'000, 10'000, 100'000, 1'000'000};
    lua_getglobal(state, "CreateScaledDecimal");
    lua_pushinteger(state, std::llround(value * factors[digits]));
    lua_pushinteger(state, digits);
}

constexpr double max_scaled = 1.0e8;

struct AttributePart {
    int index{}; // Zero without a number.
    bool nested{};
};

// Matches "name", "name.part", "name[2]" and "name[2].part" below a parent path.
std::optional<AttributePart> attribute_part(const RuleAttribute& attribute, std::string_view parent,
                                            std::string_view name) {
    auto path = attribute.path;
    if (!path.starts_with(parent)) return std::nullopt;
    path.remove_prefix(parent.size());
    if (!path.starts_with(name)) return std::nullopt;
    path.remove_prefix(name.size());
    AttributePart part;
    if (path.starts_with('[')) {
        const auto close = path.find(']');
        if (close == path.npos) return std::nullopt;
        std::from_chars(path.data() + 1, path.data() + close, part.index);
        path.remove_prefix(close + 1);
    }
    part.nested = attribute.type == AttributeType::complex || path.starts_with('.');
    return part.nested || path.empty() ? std::optional(part) : std::nullopt;
}

bool push_value(lua_State* state, const RuleAttribute& attribute, AttributeType type) {
    const auto text = attribute.text;
    switch (type) {
        case AttributeType::integer:
            if (const auto value = number<int>(text)) {
                lua_pushinteger(state, *value);
                return true;
            }
            return false;
        case AttributeType::real: {
            const auto value = number<double>(text);
            if (!value || std::abs(*value) > max_scaled) return false;
            // Rules may print a native value, so keep the decimals it was encoded with.
            const auto point = text.find('.');
            const auto digits = attribute.type || text.find_first_of("eE") != text.npos ? 3 :
                point == text.npos ? 0 : static_cast<int>(std::min<std::size_t>(6, text.size() - point - 1));
            prepare_scaled(state, *value, digits);
            lua_call(state, 2, 1);
            return true;
        }
        case AttributeType::boolean:
            if (text != "true" && text != "false") return false;
            lua_pushboolean(state, text == "true");
            return true;
        default:
            if (text.empty()) return false;
            lua_pushlstring(state, text.data(), text.size());
            return true;
    }
}

// What binds the attributes of a table: the type of a feature or of an associated
// record, or the complex attribute that owns a path such as "sectorCharacteristics[1].".
// The view lasts while the table does.
std::string_view container_of(lua_State* state, int table, std::string_view parent) {
    lua_pushliteral(state, "Code");
    const auto* type = lua_rawget(state, table) == LUA_TSTRING ? lua_tostring(state, -1) : nullptr;
    lua_pop(state, 1);
    if (type) return type;
    parent.remove_suffix(1);
    if (parent.ends_with(']')) parent = parent.substr(0, parent.rfind('['));
    const auto dot = parent.rfind('.');
    return dot == parent.npos ? parent : parent.substr(dot + 1);
}

// Lua's __index of a feature and of its complex attributes. It decodes only
// what the rule asks for and keeps the result in the table. Both upvalues, the
// feature and its methods, belong to the rule state. Lua reports errors with
// longjmp, so nothing here may own memory.
int feature_index(lua_State* state) {
    constexpr int self = 1;
    constexpr int key = 2;
    if (lua_type(state, key) != LUA_TSTRING) return 0;
    const char* name = lua_tostring(state, key);
    if (*name >= 'A' && *name <= 'Z') {
        lua_pushvalue(state, key);
        lua_rawget(state, lua_upvalueindex(2));
        return 1;
    }
    if (*name == '!' || *name == '@') {
        // The catalogue's marks for "may be unbound" and "keep unknown values".
        lua_pushstring(state, name + 1);
        lua_replace(state, key);
        name = lua_tostring(state, key);
        lua_pushvalue(state, key);
        if (lua_rawget(state, self) != LUA_TNIL) return 1;
        lua_pop(state, 1);
    }
    const auto& feature = *static_cast<const RuleFeature*>(lua_touserdata(state, lua_upvalueindex(1)));
    lua_pushliteral(state, "_path");
    const bool nested = lua_rawget(state, self) == LUA_TSTRING;
    const char* parent = nested ? lua_tostring(state, -1) : "";
    const auto push_part = [&](const RuleAttribute& attribute, AttributePart part, AttributeType type) {
        if (!part.nested) return push_value(state, attribute, type);
        lua_createtable(state, 0, 4);
        lua_pushliteral(state, "_path");
        if (part.index) {
            lua_pushfstring(state, "%s%s[%d].", parent, name, part.index);
        } else {
            lua_pushfstring(state, "%s%s.", parent, name);
        }
        lua_rawset(state, -3);
        lua_getmetatable(state, self);
        lua_setmetatable(state, -2);
        return true;
    };
    // The next item after the given one. A later entry replaces an earlier
    // one, so conversions can refine what the crosswalk supplied.
    const auto next = [&](int after) {
        std::pair<const RuleAttribute*, AttributePart> found{};
        for (const auto& attribute : feature.attributes()) {
            const auto part = attribute_part(attribute, parent, name);
            if (!part || part->index <= after || (found.first && part->index > found.second.index)) continue;
            found = {&attribute, *part};
        }
        return found;
    };
    const auto [first, part] = next(-1);
    const auto* known = catalogueAttribute(name);
    const auto type = first && first->type ? *first->type : known ? known->type : AttributeType::text;
    const bool repeats = first && first->type && !part.nested ? first->repeats :
        known ? attributeRepeats(*known, container_of(state, self, parent)) : part.index > 0;
    if (!repeats) {
        if (!first || !push_part(*first, part, type)) return 0;
    } else {
        lua_createtable(state, 1, 0);
        const auto list = lua_absindex(state, -1);
        lua_Integer count = 0;
        for (auto item = next(-1); item.first; item = next(item.second.index)) {
            if (type == AttributeType::integer && !item.second.nested) {
                each_integer(item.first->text, [&](int value) {
                    lua_pushinteger(state, value);
                    lua_seti(state, list, ++count);
                });
            } else if (push_part(*item.first, item.second, type)) {
                lua_seti(state, list, ++count);
            }
        }
    }
    lua_pushvalue(state, key);
    lua_pushvalue(state, -2);
    lua_rawset(state, self);
    return 1;
}

} // namespace

void push_scaled(lua_State* state, double value) {
    if (!std::isfinite(value) || std::abs(value) > max_scaled) {
        lua_pushnil(state);
        return;
    }
    prepare_scaled(state, value, 3);
    call(state, 2, 1);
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

void Rules::push_feature() {
    auto* state = state_.get();
    lua_createtable(state, 0, 12);
    lua_pushstring(state, feature_.type());
    lua_setfield(state, -2, "Code");
    lua_pushinteger(state, feature_.primitive());
    lua_setfield(state, -2, "PrimitiveType");
    if (feature_.native()) {
        lua_pushboolean(state, true);
        lua_setfield(state, -2, "_native");
    }
    lua_rawgeti(state, LUA_REGISTRYINDEX, feature_metatable_);
    lua_setmetatable(state, -2);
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

    lua_createtable(state, 0, 1);
    lua_pushlightuserdata(state, &feature_);
    load_script(state, host, "ChartViewerHost");
    call(state, 0, 1);
    lua_pushcclosure(state, feature_index, 2);
    lua_setfield(state, -2, "__index");
    feature_metatable_ = luaL_ref(state, LUA_REGISTRYINDEX);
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
    lua_createtable(state, 0, 13);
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
    lua_pushlstring(state, settings.language.data(), settings.language.size());
    lua_setfield(state, context, "PreferredLanguage");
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
    const bool known = catalogue_->rules.contains(name);
    lua_getglobal(state, "require");
    lua_pushstring(state, known ? name.c_str() : "Default");
    call(state, 1, 0);
    if (!known) {
        // The catalogue marks features of types that it does not know.
        lua_getglobal(state, "Default");
        lua_setglobal(state, name.c_str());
    }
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
        if (feature.acronym == "BRIDGE" && primitive != 1 && (!feature.native_s101 || community_mark(feature))) {
            const bool horizontal = !get(feature, "HORCLR").empty();
            if (bridge_opens(feature)) {
                if (horizontal || has(feature, "VERCOP") || !get(feature, "VERCCL").empty()) {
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
