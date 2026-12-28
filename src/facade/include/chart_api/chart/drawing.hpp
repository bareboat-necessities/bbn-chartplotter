#pragma once
#include "coordinates.hpp"
#include "overlay_geometry.hpp"
namespace chart {
using chart_api::chart::OverlayId;
using chart_api::chart::OverlayGlyph;
using chart_api::chart::OverlayCollision;
using chart_api::chart::OverlayDepth;
using chart_api::chart::OverlayStyle;
using chart_api::chart::OverlayPolicy;
using chart_api::chart::OverlayPoint;
using chart_api::chart::OverlaySymbol;
using chart_api::chart::OverlayPolyline;
using chart_api::chart::OverlayPolygon;
using chart_api::chart::OverlayCircle;
using chart_api::chart::OverlayText;
using chart_api::chart::OverlayAnnotation;
using chart_api::chart::OverlayScreenPath;
using chart_api::chart::OverlayImage;
using chart_api::chart::OverlayRaster;
using chart_api::chart::OverlayPaths;
using chart_api::chart::OverlayHighlight;
using chart_api::chart::OverlayGeometry;
using chart_api::chart::DynamicOverlay;
using chart_api::chart::OverlayBatch;
using chart_api::chart::OverlayBatchResult;
using chart_api::chart::OverlayHit;
}

#include <string_view>
namespace chart { unsigned screenCharacterColumns(std::string_view character); }
