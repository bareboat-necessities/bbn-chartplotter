/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "facade/runtime/viewer_status.hpp"
#include <chart_api/chart/language.hpp>
#include "core/navigation.hpp"
#include "portrayal/palette.hpp"

#include <algorithm>
#include <cmath>
#include <format>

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

StatusContent ViewerStatus::content(const StatusContext& context) const {
    const bool english = ui::language() == "en";
    using Icon = StatusIcon;
    using Rank = StatusPriority;
    const auto& display = layers.display;
    const auto& providers = layers.providers;
    const auto& view = context.view;
    const auto& plan = context.plan;
    const bool worldOverview = context.worldOverview;
    const bool reliefActive = context.reliefActive;
    const bool planarRelief = view.relief.mode == chart::ReliefPresentation::shaded;
    StatusContent result;
    auto& fields = result.fields;
    fields.reserve(12);
    const auto add = [&](Icon icon, std::string text, Rank rank = Rank::normal, std::string detail = {}) {
        fields.push_back({icon, std::move(text), rank, std::move(detail)});
    };
    const auto warning = [&](std::string text, std::string detail = {}) {
        add(Icon::warning, std::move(text), Rank::warning, std::move(detail));
    };
    const auto scale = std::format("1:{:.0f}", displayedScale(view));
    add(Icon::scale, scale, Rank::important, ui::tr("Scale") + " " + scale);
    const auto center = toGeographic(view.center);
    const auto position = std::format("{:.5f}°{}  {:.5f}°{}", std::abs(center.latitude),
        center.latitude < 0 ? 'S' : 'N', std::abs(center.longitude), center.longitude < 0 ? 'W' : 'E');
    add(Icon::center, position, Rank::normal, ui::tr("Center") + " " + position);
    if (!worldOverview && !official && display.showsNautical() && !plan.charts.empty()) {
        if (const auto* key = context.centerChart) {
            const auto& name = key->name.empty() ? key->id : key->name;
            auto detail = ui::tr("Center chart") + " " + name;
            if (key->band) detail += std::format(" · {} {}", english ? "band" : ui::tr("Band"), key->band);
            if (key->scale) detail += std::format(" · 1:{}", key->scale);
            add(Icon::chart, name, Rank::important, std::move(detail));
        } else {
            add(Icon::chart, english ? std::format("{} chart{}", plan.charts.size(), plan.charts.size() == 1 ? "" : "s") :
                std::format("{} {}", ui::tr("Charts"), plan.charts.size()));
        }
    }
    if (!worldOverview && !official && display.showsNautical()) {
        for (const auto& active : plan.charts) {
            if (!active.chart->warning.empty()) warning(active.chart->name, ui::tr("Chart warning") + " · " + active.chart->name + " · " + active.chart->warning);
        }
    }
    const double resolution = groundMetresPerPixel(view);
    add(Icon::resolution, resolution >= 1000 ? std::format("{:.0f} m/px", resolution) :
        std::format("{:.3g} m/px", resolution), Rank::optional);
    if (worldOverview) add(Icon::chart, ui::tr("World"), Rank::normal, ui::tr("World overview"));
    if (display.visibility.mode != chart::DeclutterMode::standard) {
        add(Icon::layers, ui::tr(declutterLabel(display.visibility.mode)));
    }
    if (context.menuOpen) add(Icon::layers, ui::tr("Layers"), Rank::normal, english ? "Layers menu" : ui::tr("Layers"));
    if (display.layers != chart::allChartLayers || !display.nautical) {
        std::string list;
        for (const auto& entry : builtInLayers) {
            if (entry.layer == chart::ChartLayer::relief && !context.reliefEnabled) continue;
            if (!display.shows(entry.layer)) continue;
            if (!list.empty()) list += ", ";
            list += english ? std::string(entry.option) : ui::tr(entry.label);
        }
        add(Icon::layers, display.showsNautical() ? ui::tr("Filtered") : ui::tr("Charts off"), Rank::normal,
            ui::tr("Layers") + " " + (list.empty() ? (english ? "hidden" : ui::tr("Hidden")) : list));
    }
    if (providers != initialProviders) {
        std::string list;
        const auto append = [&](std::string_view id) {
            if (!list.empty()) list += ", ";
            list += id;
        };
        for (const auto provider : activeChartProviders) {
            if (providers.charts.contains(provider)) append(chartProvider(provider).id);
        }
        if (providers.charts.contains(ChartProvider::local)) append("local");
        if (providers.noaaTiles) append("noaa-tiles");
        if (list.empty()) list = english ? "none" : "—";
        add(Icon::chart, list, Rank::normal, ui::tr("Providers") + " " + list);
    }
    if (!worldOverview && (!reliefActive || planarRelief) && !official &&
        (display.shows(chart::ChartLayer::soundings) || display.shows(chart::ChartLayer::symbols)) &&
        (display.inspecting() || display.soundingUnit != chart::SoundingUnit::metres)) {
        const std::string unit(soundingUnitLabel(display.soundingUnit));
        add(Icon::depth, unit, Rank::important, ui::tr("Depths in") + " " + unit);
    }
    if (view.rotation != 0 || view.tilt != 0) {
        const auto rotation = std::format("{:.0f}°", view.rotation);
        const auto tilt = std::format("{:.0f}°", view.tilt);
        add(Icon::rotation, rotation, Rank::normal, ui::tr("Rotation") + " " + rotation);
        add(Icon::tilt, tilt, Rank::normal, ui::tr("Tilt") + " " + tilt);
    }
    if (pendingPalette) {
        add(Icon::loading, english ? std::format("Loading {} palette", palette_name(*pendingPalette)) :
            ui::tr("Loading") + " · " + ui::tr(paletteLabel(*pendingPalette)), Rank::activity);
    } else if (palette != chart::ChartPalette::day) {
        add(Icon::palette, ui::tr(paletteLabel(palette)), Rank::optional,
            english ? std::format("{} palette", paletteLabel(palette)) : ui::tr(paletteLabel(palette)));
    }
    if (!context.inspection.empty()) add(Icon::selection, std::string(context.inspection), Rank::selection);
    if (rasterPending && !context.offline) {
        add(Icon::loading, "NOAA", Rank::activity, ui::tr("Loading NOAA portrayal"));
    } else if (official) {
        add(Icon::chart, "NOAA S-52", Rank::important);
    }
    if (reliefActive) {
        if (normalizedRegionalResident) add(Icon::relief, ui::tr("Shaded"), Rank::normal, ui::tr("Shaded relief"));
        else if (draftAvailable) add(Icon::relief, ui::tr("Draft"), Rank::normal, ui::tr("Worldwide draft relief"));
        else if (reliefReady) warning(ui::tr("Relief unavailable"));
        if (reliefLimited) warning(std::format("Relief CPU · {}", reliefLimited),
            std::format("{} relief tile(s) waiting for CPU memory", reliefLimited));
        else if (!worldOverview && !reliefReady) add(Icon::loading, ui::tr("Relief"), Rank::activity, ui::tr("Loading relief detail"));
        if (gpuLimitedRelief) warning(std::format("Relief GPU · {}", gpuLimitedRelief),
            std::format("{} relief tile(s) limited by GPU memory", gpuLimitedRelief));
    }
    if (!display.inspecting() && std::ranges::any_of(plan.charts, [](const auto& entry) {
            return bool(entry.chart->rasterPage);
        })) {
        add(Icon::chart, "BSB", Rank::normal, "BSB raster");
    }
    const bool customSafety = this->customSafety();
    if (safetyInput) {
        result.editor = std::format("{} (m) {}_", ui::tr(safetyLabel(*safetyInput)), safetyText);
        result.validation = safetyError;
    } else if (customSafety) {
        if (const auto depth = requestedSafety.portrayal.safety_depth) {
            add(Icon::safety, english ? std::format("Depth {:.6g} m", *depth) :
                std::format("{} · {} {:.6g} m", ui::tr("Requested"), ui::tr("Safety depth"), *depth), Rank::normal,
                english ? std::format("Requested depth {:.6g} m", *depth) : std::string{});
        }
        if (const auto contour = requestedSafety.portrayal.safety_contour) {
            add(Icon::safety, english ? std::format("Contour {:.6g} m", *contour) :
                std::format("{} · {} {:.6g} m", ui::tr("Requested"), ui::tr("Safety contour"), *contour), Rank::normal,
                english ? std::format("Requested contour {:.6g} m", *contour) : std::string{});
        }
        add(Icon::safety, std::format("Gen {}", safetyStatus.effective.revision), Rank::optional,
            std::format("Active safety generation {}", safetyStatus.effective.revision));
        if (safetyStatus.state == chart::SafetyPreparationState::pending) {
            const auto count = std::format("{}/{}", safetyStatus.prepared, safetyStatus.required);
            add(Icon::loading, (english ? "Safety " : ui::tr("Safety change pending") + " ") + count, Rank::safety,
                "Safety change pending (" + count + " ENCs ready, view coverage may lag)");
        } else if (safetyStatus.state == chart::SafetyPreparationState::failed) {
            std::string failure = ui::tr("Safety change failed");
            if (!safetyStatus.unavailable.empty()) {
                failure += std::format(" ({} ENCs unavailable)", safetyStatus.unavailable.size());
            }
            if (!safetyStatus.error.empty()) failure += " | " + safetyStatus.error;
            else if (!safetyStatus.unavailable.empty()) failure += " | " + safetyStatus.unavailable.begin()->second;
            add(Icon::warning, english ? "Safety failed" : ui::tr("Safety change failed"), Rank::safety, std::move(failure));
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
            auto value = std::format("{:.6g}", minimum);
            if (maximum != minimum) value += std::format("–{:.6g}", maximum);
            add(Icon::safety, english ? std::format("Active {} {} m", name, value) :
                std::format("{} · {} {} m", ui::tr("Effective"), ui::tr(name == "depth" ? "Safety depth" : "Safety contour"), value), Rank::important,
                english ? std::format("Effective safety {} {} m", name, value) : std::string{});
        };
        if (minimumDepth) range("depth", *minimumDepth, *maximumDepth);
        if (minimumContour) range("contour", *minimumContour, *maximumContour);
        if (unavailable) add(Icon::warning, ui::tr("No contour"), Rank::safety,
            std::format("Safety contour unavailable for {} ENC(s)", unavailable));
    }
    if (!finished && progress.total) {
        const auto count = std::format("{}/{}", progress.completed, progress.total);
        add(Icon::loading, count + (progress.label.empty() ? "" : " · " + progress.label), Rank::activity,
            (english ? "Loading charts (" + count + " complete)" : ui::tr("Loading charts") + " (" + count + ")") + (progress.label.empty() ? "" : " · " + progress.label));
        result.progress = std::min(1., static_cast<double>(progress.completed) / progress.total);
    } else if (!finished || !plan.settled()) {
        add(Icon::loading, !finished && !progress.label.empty() ? progress.label : ui::tr("Loading charts"), Rank::activity);
    } else {
        if (!error.empty()) warning(context.chartsEmpty ? ui::tr("Chart loading failed") : ui::tr("Some charts could not be loaded"));
        if (!plan.missing.empty()) warning(english ? std::format("{} unavailable", plan.missing.size()) :
            ui::tr("Unavailable") + " · " + std::to_string(plan.missing.size()),
            english ? std::format("{} chart(s) unavailable", plan.missing.size()) :
            ui::tr("Charts") + " · " + ui::tr("Unavailable") + " · " + std::to_string(plan.missing.size()));
        if (plan.truncated) warning(ui::tr("Chart coverage limited"));
        if (context.activity == Activity::visible && (!customSafety ||
            safetyStatus.state == chart::SafetyPreparationState::active)) {
            add(Icon::loading, ui::tr("Coverage"), Rank::activity, ui::tr("Updating view coverage"));
        } else if (context.activity == Activity::background) {
            add(Icon::loading, ui::tr("Caching"), Rank::activity, ui::tr("Preparing charts in the background"));
        }
    }
    if (const auto limited = std::max(chartMemory.limited, plan.resourceLimited.size())) {
        warning(std::format("{} · {}", ui::tr("Chart memory"), limited), english ? std::format("{} chart(s) limited by memory", limited) :
            std::format("{} · {} · {}", ui::tr("Memory limit"), ui::tr("Charts"), limited));
    }
    if (gpuLimitedTiles) warning(std::format("Chart GPU · {}", gpuLimitedTiles),
        std::format("{} chart tiles unavailable in GPU memory", gpuLimitedTiles));
    if (chartMemory.budget != 0 && (context.profile || chartMemory.bytes > chartMemory.budget)) {
        constexpr std::size_t mebibyte = 1024 * 1024;
        const auto memory = std::format("{}/{} MiB", chartMemory.bytes / mebibyte, chartMemory.budget / mebibyte);
        add(Icon::memory, memory, Rank::optional, ui::tr("Chart memory") + " " + memory);
    }
    if (diskCacheOverBudget) warning(ui::tr("Cache over quota"), english ? "Disposable chart cache over quota" : ui::tr("Cache over quota"));
    if (const auto* quilt = context.quilt) {
        if (!quilt->reference.empty()) {
            add(Icon::chart, (quilt->single ? ui::tr("Only") + " " : "Ref ") + quilt->reference, Rank::important,
                (quilt->single ? "Single chart " : ui::tr("Reference") + " ") + quilt->reference);
        }
        if (!quilt->hidden.empty()) add(Icon::hidden, std::to_string(quilt->hidden.size()), Rank::normal,
            std::format("{} {}", ui::tr("Hidden charts"), quilt->hidden.size()));
    }
    return result;
}

} // namespace chart::app
