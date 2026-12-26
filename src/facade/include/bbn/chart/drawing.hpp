#pragma once
#include "coordinates.hpp"
#include "overlay_geometry.hpp"
namespace chart {
using bbn::chart::OverlayId;
using bbn::chart::OverlayGlyph;
using bbn::chart::OverlayCollision;
using bbn::chart::OverlayDepth;
using bbn::chart::OverlayStyle;
using bbn::chart::OverlayPolicy;
using bbn::chart::OverlayPoint;
using bbn::chart::OverlaySymbol;
using bbn::chart::OverlayPolyline;
using bbn::chart::OverlayPolygon;
using bbn::chart::OverlayCircle;
using bbn::chart::OverlayText;
using bbn::chart::OverlayAnnotation;
using bbn::chart::OverlayScreenPath;
using bbn::chart::OverlayImage;
using bbn::chart::OverlayRaster;
using bbn::chart::OverlayPaths;
using bbn::chart::OverlayHighlight;
using bbn::chart::OverlayGeometry;
using bbn::chart::DynamicOverlay;
using bbn::chart::OverlayBatch;
using bbn::chart::OverlayBatchResult;
using bbn::chart::OverlayHit;
}

#include <string_view>
namespace chart { unsigned screenCharacterColumns(std::string_view character); }
