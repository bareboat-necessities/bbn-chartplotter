/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "app/viewer_status.hpp"
#include "core/navigation.hpp"
#include "portrayal/palette.hpp"

#include <algorithm>
#include <iomanip>
#include <sstream>

namespace chart::app {

namespace {

std::string_view soundingUnitLabel(chart::SoundingUnit unit) {
    switch (unit) {
    case chart::SoundingUnit::metres: return "m";
    case chart::SoundingUnit::feet: return "ft";
    case chart::SoundingUnit::fathoms: return "fathoms";
    case chart::SoundingUnit::any: return {};
    }
    return {};
}

std::string_view declutterLabel(chart::DeclutterMode mode) {
    switch (mode) {
    case chart::DeclutterMode::standard: return "Standard";
    case chart::DeclutterMode::overview: return "Overview (generalized)";
    case chart::DeclutterMode::full: return "Full (inspection)";
    }
    return {};
}

} // namespace

std::string_view paletteLabel(chart::ChartPalette palette) {
    switch (palette) {
    case chart::ChartPalette::day: return "Day";
    case chart::ChartPalette::dusk: return "Dusk";
    case chart::ChartPalette::night: return "Night";
    }
    return "Unknown";
}

const char* safetyLabel(SafetyField field) {
    return field == SafetyField::contour ? "Safety contour" : "Safety depth";
}

bool ViewerStatus::customSafety() const {
    return requestedSafety.revision || requestedSafety.portrayal.safety_depth ||
           requestedSafety.portrayal.safety_contour;
}

std::string ViewerStatus::title(const TitleContext& context) const {
    const auto& display = layers.display;
    const auto& providers = layers.providers;
    const auto& view = context.view;
    const auto& plan = context.plan;
    const bool worldOverview = context.worldOverview;
    const bool reliefActive = context.reliefActive;
    const bool planarRelief = view.relief.mode == chart::ReliefPresentation::shaded;
    const bool detailedReliefActive = reliefActive && !worldOverview;
    const double groundMeters = chart::groundMetresPerPixel(view);
    std::ostringstream label;
    label << "BBN Chartplotter | " << std::setprecision(3) << groundMeters << " m/px";
    if (worldOverview) label << " | World overview";
    if (display.visibility.mode != chart::DeclutterMode::standard) {
        label << " | " << declutterLabel(display.visibility.mode);
    }
    if (context.menuOpen) label << " | Layers menu";
    if (display.layers != chart::allChartLayers || !display.nautical) {
        label << " | Layers ";
        std::string_view separator;
        for (const auto& entry : builtInLayers) {
            if (entry.layer == chart::ChartLayer::relief && !context.reliefEnabled) continue;
            if (!display.shows(entry.layer)) continue;
            label << separator << entry.option;
            separator = ", ";
        }
        if (separator.empty()) label << "hidden";
    }
    if (providers != initialProviders) {
        label << " | Providers ";
        std::string_view separator;
        const auto append = [&](std::string_view id) {
            label << separator << id;
            separator = ", ";
        };
        for (const auto provider : activeChartProviders) {
            if (providers.charts.contains(provider)) append(chartProvider(provider).id);
        }
        if (providers.charts.contains(ChartProvider::local)) append("local");
        if (providers.noaaTiles) append("noaa-tiles");
        if (separator.empty()) label << "none";
    }
    if (!worldOverview && (!reliefActive || planarRelief) && !official &&
        (display.shows(chart::ChartLayer::soundings) || display.shows(chart::ChartLayer::symbols)) &&
        (display.inspecting() || display.soundingUnit != chart::SoundingUnit::metres)) {
        label << " | Depths in " << soundingUnitLabel(display.soundingUnit);
    }
    if (view.rotation != 0 || view.tilt != 0) {
        label << std::fixed << std::setprecision(0) << " | Rotation " << view.rotation << "° | Tilt "
              << view.tilt << "°";
    }
    if (pendingPalette) {
        label << " | Loading " << chart::palette_name(*pendingPalette) << " palette";
    } else if (palette != chart::ChartPalette::day) {
        label << " | " << paletteLabel(palette) << " palette";
    }
    if (!context.inspection.empty()) label << " | " << context.inspection;
    if (rasterPending && !context.offline) {
        label << " | Loading NOAA portrayal";
    } else if (official) {
        label << " | NOAA S-52";
    }
    if (reliefActive) {
        if (normalizedRegionalResident) label << " | Shaded relief";
        else if (draftAvailable) label << " | Worldwide draft relief";
        else if (reliefReady) label << " | Relief unavailable";
        if (reliefLimited) label << " | " << reliefLimited << " relief tile(s) waiting for CPU memory";
        else if (detailedReliefActive && !reliefReady) label << " | Loading relief detail";
        if (gpuLimitedRelief) label << " | " << gpuLimitedRelief << " relief tile(s) limited by GPU memory";
    }
    if (!display.inspecting() && std::ranges::any_of(plan.charts, [](const auto& entry) {
            return bool(entry.chart->rasterPage);
        })) {
        label << " | BSB raster";
    }
    const bool customSafety = this->customSafety();
    if (safetyInput) {
        label << " | " << safetyLabel(*safetyInput) << " (m) " << safetyText << '_';
        if (!safetyError.empty()) label << " | " << safetyError;
    } else if (customSafety) {
        label << std::defaultfloat << std::setprecision(6);
        if (const auto depth = requestedSafety.portrayal.safety_depth) label << " | Requested depth " << *depth << " m";
        if (const auto contour = requestedSafety.portrayal.safety_contour) label << " | Requested contour " << *contour << " m";
        label << " | Active safety generation " << safetyStatus.effective.revision;
        if (safetyStatus.state == chart::SafetyPreparationState::pending) {
            label << " | Safety change pending (" << safetyStatus.prepared << '/' << safetyStatus.required
                  << " ENCs ready, view coverage may lag)";
        } else if (safetyStatus.state == chart::SafetyPreparationState::failed) {
            label << " | Safety change failed";
            if (!safetyStatus.unavailable.empty()) label << " (" << safetyStatus.unavailable.size() << " ENCs unavailable)";
            if (!safetyStatus.error.empty()) label << " | " << safetyStatus.error;
            else if (!safetyStatus.unavailable.empty()) label << " | " << safetyStatus.unavailable.begin()->second;
        } else if (finished && context.updatingCoverage) {
            label << " | Updating view coverage";
        }
    }
    if (customSafety && !worldOverview && !official && !plan.charts.empty()) {
        std::optional<double> minimumContour, maximumContour, minimumDepth, maximumDepth;
        std::size_t unavailable{};
        for (const auto& active : plan.charts) {
            if (active.chart->rasterPage) continue;
            const auto& safety = active.chart->safetyPortrayal;
            if (!safety) {
                ++unavailable;
                continue;
            }
            minimumDepth = std::min(safety->depth, minimumDepth.value_or(safety->depth));
            maximumDepth = std::max(safety->depth, maximumDepth.value_or(safety->depth));
            if (const auto contour = safety->effectiveContour) {
                minimumContour = std::min(*contour, minimumContour.value_or(*contour));
                maximumContour = std::max(*contour, maximumContour.value_or(*contour));
            } else {
                ++unavailable;
            }
        }
        const auto range = [&](std::string_view name, double minimum, double maximum) {
            label << " | " << name << ' ' << minimum;
            if (maximum != minimum) label << "–" << maximum;
            label << " m";
        };
        label << std::defaultfloat << std::setprecision(6);
        if (minimumDepth) range("Effective safety depth", *minimumDepth, *maximumDepth);
        if (minimumContour) range("Effective safety contour", *minimumContour, *maximumContour);
        if (unavailable) label << " | Safety contour unavailable for " << unavailable << " ENC(s)";
    }
    if (!finished) {
        label << " | " << (progress.total == 0 && !progress.label.empty() ? progress.label : "Loading charts");
        if (progress.total != 0) {
            label << " (" << progress.completed << '/' << progress.total << " complete)";
        }
    } else if (!plan.settled()) {
        // Loading stopped, but the current view's charts are still on their way.
        label << " | Loading charts";
    } else if (!error.empty()) {
        label << (context.chartsEmpty ? " | Chart loading failed" : " | Some charts could not be loaded");
    }
    if (finished && plan.settled()) {
        // A settled view can still lack coverage; say so rather than look complete.
        if (!plan.missing.empty()) label << " | " << plan.missing.size() << " chart(s) unavailable";
        if (plan.truncated) label << " | Chart coverage limited";
    }
    if (const auto limited = std::max(chartMemory.limited, plan.resourceLimited.size()); limited != 0) {
        label << " | " << limited << " chart(s) limited by memory";
    }
    if (gpuLimitedTiles) label << " | " << gpuLimitedTiles << " chart tiles unavailable in GPU memory";
    if (chartMemory.budget != 0 && (context.profile || chartMemory.bytes > chartMemory.budget)) {
        constexpr std::size_t mebibyte = 1024 * 1024;
        label << " | Chart memory " << chartMemory.bytes / mebibyte << '/' << chartMemory.budget / mebibyte << " MiB";
    }
    if (diskCacheOverBudget) label << " | Disposable chart cache over quota";
    return label.str();
}

} // namespace chart::app
