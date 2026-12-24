/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "enc/s57_crosswalk.hpp"

#include <utility>

namespace chart::s57 {

// S-65 Annex B 2.1.0 feature relationships.
// The feature codes name the IHO portrayal modules, which choose the exact SVGs.
inline constexpr std::pair<std::string_view, const char*> feature_codes[]{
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

inline constexpr std::pair<std::string_view, const char*> geometry_codes[]{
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

inline constexpr Attribute attributes[]{
    {"BCNSHP", "beaconShape", ValueKind::integer}, {"BOYSHP", "buoyShape", ValueKind::integer},
    {"CATAIR", "categoryOfAirportAirfield", ValueKind::list}, {"CATACH", "categoryOfAnchorage", ValueKind::list},
    {"CATREA", "categoryOfRestrictedArea", ValueKind::list},
    {"CATSCF", "categoryOfSmallCraftFacility", ValueKind::list},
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

using FieldAlias = std::pair<std::string_view, std::string_view>;

// Attributes that S-101 moved into complex attributes or renamed.
inline constexpr FieldAlias aliases[]{
    {"OBJNAM", "featureName.name"}, {"NOBJNM", "featureName.name[1]"},
    {"DATSTA", "fixedDateRange.dateStart"}, {"DATEND", "fixedDateRange.dateEnd"},
    {"PERSTA", "periodicDateRange.dateStart"}, {"PEREND", "periodicDateRange.dateEnd"},
    {"INFORM", "information.text"}, {"TXTDSC", "information.fileReference"},
    {"NINFOM", "information.text[1]"}, {"NTXTDS", "information.fileReference[1]"},
    {"HORCLR", "horizontalClearanceFixed.horizontalClearanceValue"},
    {"VERCLR", "verticalClearanceFixed.verticalClearanceValue"},
    {"VERCOP", "verticalClearanceOpen.verticalClearanceValue"},
    {"VERCCL", "verticalClearanceClosed.verticalClearanceValue"},
    {"VERCSA", "verticalClearanceSafe.verticalClearanceValue"},
    {"VALACM", "valueOfAnnualChangeInMagneticVariation"},
    {"SIGPER", "rhythmOfLight.signalPeriod"}, {"LITCHR", "rhythmOfLight.lightCharacteristic"},
    {"SECTR1", "sectorLimit.sectorLimitOne"}, {"SECTR2", "sectorLimit.sectorLimitTwo"},
    {"VERDAT", "verticalDatum"}, {"POSACC", "horizontalPositionUncertainty"},
    {"VERACC", "verticalUncertainty"}, {"QUAPOS", "qualityOfHorizontalMeasurement"},
    {"SCAMAX", "scaleMaximum"}, {"CSCALE", "maximumDisplayScale"}, {"CATCOV", "categoryOfCoverage"},
};

} // namespace chart::s57

namespace chart {

// One property under the names of both standards. S-57 and Inland ENC marks
// carry the acronym, S-101 and OSEA marks the feature catalogue's path.
struct Field {
    std::string_view s57;
    std::string_view s101;

    constexpr Field(std::string_view acronym, std::string_view path) : s57(acronym), s101(path) {}
    // Names without a counterpart, such as the marks' own properties, stay the same.
    consteval Field(const char* acronym) : s57(acronym), s101(acronym) {
        for (const auto& attribute : s57::attributes) {
            if (attribute.source == s57) s101 = attribute.target;
        }
        for (const auto& [source, target] : s57::aliases) {
            if (source == s57) s101 = target;
        }
    }

    [[nodiscard]] constexpr std::string_view in(bool native) const { return native ? s101 : s57; }
};

// S-101 moves these into the complex attribute of a mark or spatial association.
inline constexpr Field signalPeriod{"SIGPER", "signalPeriod"}; // Of a fog signal. Lights nest it.
inline constexpr Field topmarkShape{"TOPSHP", "topmark.topmarkDaymarkShape"};
inline constexpr Field spatialQuality{"QUAPOS", "_spatialQuality.qualityOfHorizontalMeasurement"};

} // namespace chart
