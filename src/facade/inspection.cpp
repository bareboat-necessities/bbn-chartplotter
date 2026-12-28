/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include <chart_api/chart/language.hpp>
#include "inspection_model.hpp"
#include "scene.hpp"
#include <chart_api/chart/inspector.hpp>
#include "scheduler/worker_pool.hpp"
#include <chart_api/chart/text_layout.hpp>
#include "core/raster.hpp"

#ifdef CHART_API_HAS_FEATURE_DATABASE
#include "charts/dataset_generation.hpp"
#include "enc/osea.hpp"
#include "enc/s101_text.hpp"
#endif

#include <algorithm>
#include <iostream>
#include <limits>
#include <sstream>
#include <utility>

namespace chart {
namespace {

constexpr auto highlightId = std::numeric_limits<OverlayId>::max();

std::string known(std::string_view value, std::size_t limit = 240) {
    if (value.empty()) return ui::tr("unknown");
    std::string printable(widgets::clipText(value, limit));
    for (auto& c : printable) {
        if (static_cast<unsigned char>(c) < 0x20 || c == 0x7f) c = ' ';
    }
    if (value.size() > limit) printable += "…";
    return printable;
}

std::string location(GeoPoint point) {
    std::ostringstream formatted;
    formatted.precision(9);
    formatted << point.latitude << "°, " << point.longitude << "°";
    return formatted.str();
}

#ifdef CHART_API_HAS_FEATURE_DATABASE
std::string featureLabel(const InspectionResult& inspection, const InspectionRecord& record) {
    const auto& feature = record.feature;
    auto result = known(readableType(feature.type.empty() ? feature.sourceType : feature.type), 80);
    std::string_view name = record.name;
    if (inspection.dataset && isNativeS101(inspection.dataset->metadata)) {
        const auto translated = preferredText(languageTexts(feature.attributes, "featureName", "name"), inspection.selection.language);
        if (!translated.empty()) name = translated;
    }
    if (!name.empty()) result += " " + known(name, 80);
    return result;
}

void attributes(std::ostream& out, std::string_view heading, const std::vector<FeatureAttribute>& fields) {
    if (fields.empty()) return;
    out << heading << '\n';
    for (const auto& field : fields) {
        if (out.tellp() >= 6400) return;
        out << "  " << known(field.code, 80) << " = " << known(attributeText(field.value())) << '\n';
    }
}

void details(std::ostream& out, std::string_view heading, const std::vector<FeatureAttribute>& fields, std::string_view language) {
    const auto lines = describeRecord(fields, language);
    if (lines.empty()) return;
    out << heading << '\n';
    for (const auto& line : lines) {
        if (out.tellp() >= 5800) return;
        out << "  " << known(line, 1000) << '\n';
    }
}

void printDocuments(std::ostream& out, const std::optional<SupportingTextResult>& documents) {
    if (!documents || documents->documents.empty()) return;
    out << "Supporting text documents\n";
    for (const auto& document : documents->documents) {
        out << "  " << known(document.sourceAttribute) << " = " << known(document.reference)
            << " | " << supportingTextStatusName(document.status);
        if (!document.encoding.empty()) out << " | " << known(document.encoding);
        out << '\n';
        if (!document.text.empty()) out << document.text << '\n';
        if (document.truncated) out << "  [Document text truncated at the configured byte limit]\n";
    }
    if (documents->referenceLimit) out << "  [Additional document references omitted at the configured limit]\n";
}

std::string formatInspection(const InspectionResult& result, bool profile) {
    std::ostringstream out;
    if (!result.error.empty()) out << "ENC inspection | " << known(result.error) << '\n';
    const auto& generation = result.selection.generation->version();
    if (result.record && result.dataset) {
        const auto& feature = result.record->feature;
        const auto& dataset = result.dataset->metadata;
        out << featureLabel(result, *result.record) << "\n  Chart = " << known(dataset.cell) << " | Producer = " << known(dataset.producer)
            << "\n  Source = " << known(generation.source) << " | Member = " << known(generation.member)
            << "\n  Edition = " << known(dataset.edition) << " | Update = " << known(dataset.update)
            << "\n  Fingerprint = " << known(generation.fingerprint);
        if (isNativeS101(dataset)) {
            const auto* edition = featureAttribute(dataset.sourceAttributes, "PRODUCT_EDITION");
            out << "\n  S-101 edition = " << known(edition ? attributeText(*edition) : "")
                << " | Issue date = " << known(datasetIssueDate(dataset)) << " | Signatures = not checked";
            if (const auto warning = s101ChartWarning(dataset); !warning.empty()) out << "\n  Warning = " << known(warning, 1000);
        }
        out
            << "\n  Source record = " << known(feature.sourceType) << ' ' << known(feature.sourceId)
            << " | Ordinal = " << result.selection.ordinal
            << "\n  Conversion = " << known(feature.conversion)
            << "\n  Position = " << location(result.selection.position) << '\n';
        // Show the selected block's provenance before the detailed record
        // dump, even on charts with several contributing datasets.
        if (const auto* index = featureAttribute(feature.sourceAttributes,"osea:sourceIndex")) {
            const auto prefix = "osea:source[" + attributeText(*index) + "].";
            out << "Supplementary depth information\n";
            for (const auto key : {"dataset","source","survey","edition","kind","units","datum","resolutionMetres","quality","restrictions","doi"}) {
                if (const auto* v = featureAttribute(dataset.sourceAttributes,prefix+key))
                    out << "  " << key << " = " << known(attributeText(*v)) << '\n';
            }
        }
        if (result.sounding) {
            out << "  Sounding position = " << location(result.sounding->position) << "\n  Encoded sounding = ";
            if (result.sounding->encodedDepth) {
                const auto* units = result.metadata ? result.metadata->value(MetadataCategory::depthUnits) : nullptr;
                out << *result.sounding->encodedDepth;
                if (units) out << ' ' << known(attributeText(*units));
            }
            else out << ui::tr("unknown");
            if (result.soundingUnresolved) out << " (displayed value)";
            else if (result.sounding->encodedDepth && !result.selection.sounding->encodedDepth) {
                out << " (depth suppressed in portrayal)";
            }
            out << '\n';
        }
        if (result.metadata) {
            out << "Applicable chart metadata\n";
            for (const auto& field : result.metadata->fields) {
                if (out.tellp() >= 5100) break;
                out << "  " << metadataCategoryName(field.category) << " = ";
                if (const auto* value = field.value()) out << known(attributeText(*value));
                else out << (field.ambiguous ? "conflicting" : "unresolved");
                for (const auto& observation : field.observations) {
                    if (out.tellp() >= 5100) break;
                    out << " | " << metadataMethodName(observation.method) << ' ' << observation.attribute;
                    if (!field.value()) out << '=' << known(attributeText(observation.value), 80);
                    if (observation.record) out << " [" << known(observation.record->sourceId, 80) << ']';
                }
                out << '\n';
            }
        }
        if (isNativeS101(dataset)) {
            details(out, "Details", feature.attributes, result.selection.language);
            for (const auto& information : result.information) {
                details(out, information.record.type.text(), information.record.attributes, result.selection.language);
                printDocuments(out, information.supportingText);
            }
        }
        printDocuments(out, result.supportingText);
        attributes(out, "Normalized attributes", feature.attributes);
        attributes(out, "Source attributes", feature.sourceAttributes);
        attributes(out, "Dataset attributes", dataset.sourceAttributes);
    }
    if (result.page) {
        out << "Associated ENC records\n";
        for (const auto& item : result.associations) {
            const auto& link = item.record.link;
            out << "  " << known(link.association, 80) << " | Role = " << known(link.role, 80)
                << " | Source record = " << known(link.targetLayer, 80) << ' ' << known(link.targetId, 80);
            if (item.cycle) out << " (cycle)";
            if (item.depthLimited) out << " (depth limit)";
            if (item.record.resolution == LinkResolution::ambiguous) out << " (ambiguous)";
            if (item.record.resolution == LinkResolution::missing) out << " (missing)";
            out << '\n';
            if (item.record.target) {
                const auto& feature = item.record.target->feature;
                out << "  " << featureLabel(result, *item.record.target) << '\n';
                printDocuments(out, item.supportingText);
                attributes(out, "  Normalized attributes", feature.attributes);
                attributes(out, "  Source attributes", feature.sourceAttributes);
            }
        }
        if (result.next) out << "  More associations are available.\n";
    }
    if (result.supportingTextOmitted) out << "  [Additional supporting text omitted at the inspection limit]\n";
    if (result.status == InspectionStatus::partial) out << "  Inspection data is incomplete.\n";
    if (profile) {
        out << "  Inspection queue_ms=" << std::chrono::duration<double, std::milli>(result.queuedFor).count()
            << " work_ms=" << std::chrono::duration<double, std::milli>(result.workTime).count()
            << " managed_bytes=" << result.reservation.bytes() << '\n';
    }
    return std::move(out).str();
}
#endif

} // namespace

InspectorModel::InspectorModel(double tolerance, std::shared_ptr<ResourceManager> resources,
                                       WorkerPool* workers, std::function<void()> wake, bool profile)
    : tolerance_(tolerance) {
#ifdef CHART_API_HAS_FEATURE_DATABASE
    resources_ = std::move(resources);
    if (workers) {
        inspection_ = std::make_unique<FeatureInspector>(*workers, resources_, std::move(wake),
            [](const InspectionResult& result) {
                if (!result.presentation.empty()) std::cout << result.presentation << std::flush;
            }, [profile](const InspectionResult& result) { return formatInspection(result, profile); });
    }
#else
    static_cast<void>(resources);
    static_cast<void>(workers);
    static_cast<void>(wake);
    static_cast<void>(profile);
#endif
}

void InspectorModel::select(chart_api::chart::Presentation& renderer, Point logical, bool finger) {
    constexpr double fingerReach = 16;
    // Repeated taps land a few pixels apart, but mean the same objects.
    if (finger && previousPosition_ &&
        std::hypot(logical.x - previousPosition_->x, logical.y - previousPosition_->y) <= fingerReach) {
        logical = *previousPosition_;
    }
    auto selected = dynamic_cast<Renderer&>(renderer).pick(logical, finger ? std::max(tolerance_, fingerReach) : tolerance_);
    if (finger && selected.chartPlane) {
        // Lines and areas report the probe itself. They keep the paint order, after the symbols.
        std::ranges::stable_sort(selected.chartFeatures, {}, [&](const ChartFeaturePick& hit) {
            return hit.position == *selected.chartPlane ? std::numeric_limits<double>::infinity() : hit.distancePixels;
        });
    }
    const auto count = selected.overlays.size() + selected.chartFeatures.size();
    const bool samePlace = previousPosition_ &&
        std::hypot(logical.x - previousPosition_->x, logical.y - previousPosition_->y) <= 5;
    const bool repeat = count && samePlace &&
        std::ranges::equal(selection_.overlays, selected.overlays, {}, &OverlayHit::id, &OverlayHit::id) &&
        std::ranges::equal(selection_.chartFeatures, selected.chartFeatures, [](const auto& a, const auto& b) {
            return a.generation == b.generation && a.ordinal == b.ordinal && a.sounding == b.sounding;
        });
    index_ = repeat ? (index_ + 1) % count : 0;
    selection_ = std::move(selected);
    previousPosition_ = logical;
    describe(renderer);
}

bool InspectorModel::track(chart_api::chart::Presentation& renderer, Point logical) {
    auto selected = dynamic_cast<Renderer&>(renderer).pick(logical, tolerance_);
    const bool same = std::ranges::equal(selection_.overlays, selected.overlays, {}, &OverlayHit::id, &OverlayHit::id) &&
        std::ranges::equal(selection_.chartFeatures, selected.chartFeatures, [](const auto& a, const auto& b) {
            return a.generation == b.generation && a.ordinal == b.ordinal && a.sounding == b.sounding;
        }) && selection_.rasterCoversChart == selected.rasterCoversChart && selection_.rasterChart == selected.rasterChart &&
        selection_.truncated == selected.truncated;
    const bool locationChanged = selection_.chartPlane != selected.chartPlane;
    selection_ = std::move(selected);
    previousPosition_ = logical;
    if (!same) index_ = 0;
    if (same && (count() || !locationChanged)) return false;
    describe(renderer, false);
    return true;
}

void InspectorModel::viewMoved() { previousPosition_.reset(); }

void InspectorModel::inspect(chart_api::chart::Presentation& renderer) { describe(renderer); }

void InspectorModel::next(chart_api::chart::Presentation& renderer, bool full) {
    if (!count()) return;
    index_ = (index_ + 1) % count();
    describe(renderer, full);
}

void InspectorModel::clear(chart_api::chart::Presentation& renderer) {
    cancelInspection();
    selection_ = {};
    previousPosition_.reset();
    index_ = 0;
    label_.clear();
    renderer.applyOverlayBatch({{}, {highlightId}});
}

void InspectorModel::highlight(chart_api::chart::Presentation& renderer, OverlayGeometry geometry) {
    const auto admission = renderer.applyOverlayBatch({{{highlightId, std::move(geometry),
        {color(216, 29, 143), 0, 3, 15},
        {.pickable = false, .zOrder = 50, .depth = OverlayDepth::seaLevel}}}, {}});
    if (std::ranges::find(admission.rejected, highlightId) != admission.rejected.end()) {
        label_ += " | Highlight unavailable under memory pressure";
    }
}

void InspectorModel::cancelInspection() {
    std::string{}.swap(details_);
#ifdef CHART_API_HAS_FEATURE_DATABASE
    if (inspection_) inspection_->cancel();
    requested_ = 0;
    selectedRecord_.reset();
    associationPage_.reset();
    featureLabel_.clear();
    detailsCharge_.reset();
#endif
}

bool InspectorModel::hasMoreAssociations() const {
#ifdef CHART_API_HAS_FEATURE_DATABASE
    return associationPage_ && associationPage_->next.has_value();
#else
    return false;
#endif
}

bool InspectorModel::moreAssociations() {
#ifdef CHART_API_HAS_FEATURE_DATABASE
    if (hasMoreAssociations() && inspection_->page(*associationPage_, *associationPage_->next)) {
        label_ = featureLabel_ + " | Loading associations…";
        return true;
    }
#endif
    return false;
}

void InspectorModel::refreshDetails() {
#ifdef CHART_API_HAS_FEATURE_DATABASE
    const auto primary = selectedRecord_ ? std::string_view(selectedRecord_->presentation) : std::string_view{};
    const auto linked = associationPage_ ? std::string_view(associationPage_->presentation) : std::string_view{};
    const auto size = primary.size() + linked.size();
    std::string{}.swap(details_);
    detailsCharge_.reset();
    if (size == 0) return;
    const auto bytes = std::min(size, inspectionTextLimit);
    if (resources_) {
        auto charge = resources_->tryReserve(ResourceKind::overlayGeometry, bytes + 1, Priority::visibleChart);
        if (!charge) return;
        detailsCharge_ = std::move(*charge);
    }
    details_.reserve(bytes);
    details_.append(widgets::clipText(primary, bytes));
    details_.append(widgets::clipText(linked, bytes - details_.size()));
#endif
}

bool InspectorModel::update(chart_api::chart::Presentation& renderer) {
#ifdef CHART_API_HAS_FEATURE_DATABASE
    if (!inspection_) return false;
    auto result = inspection_->take();
    if (!result || result->request != requested_) return false;
    if (result->page) {
        associationPage_ = std::move(result);
        if (associationPage_->status == InspectionStatus::deferred) {
            label_ = featureLabel_ + " | Associations deferred";
        } else if (!associationPage_->error.empty()) {
            label_ = featureLabel_ + " | Associations unavailable";
        } else {
            label_ = featureLabel_;
            if (associationPage_->status == InspectionStatus::partial) label_ += " | Associations incomplete";
            if (associationPage_->next) label_ += " | More associations (A)";
        }
        refreshDetails();
        return true;
    }
    if (result->record) {
        featureLabel_ = featureLabel(*result, *result->record) + selectionPosition_;
        if (result->status == InspectionStatus::partial) featureLabel_ += " | Inspection incomplete";
        label_ = featureLabel_;
        if (!result->highlightPaths.empty()) highlight(renderer, OverlayPaths{result->highlightPaths});
        if (result->sounding && !result->soundingUnresolved) highlight(renderer, OverlayPoint{result->sounding->position});
    } else if (result->status == InspectionStatus::cancelled) {
        label_ = "ENC inspection cancelled";
    } else {
        label_ = result->error.empty() ? "Displayed ENC record incomplete" : known(result->error);
    }
    if (result->selection.preview) return true;
    selectedRecord_ = std::move(result);
    refreshDetails();
    if (selectedRecord_->next && inspection_->page(*selectedRecord_, *selectedRecord_->next)) {
        label_ += " | Loading associations…";
    }
    return true;
#else
    static_cast<void>(renderer);
    return false;
#endif
}

void InspectorModel::describe(chart_api::chart::Presentation& renderer, bool full) {
#ifndef CHART_API_HAS_FEATURE_DATABASE
    static_cast<void>(full);
#endif
    cancelInspection();
    renderer.applyOverlayBatch({{}, {highlightId}});
    label_.clear();
    if (!selection_.chartPlane) return;
    const auto count = selection_.overlays.size() + selection_.chartFeatures.size();
    if (!count) {
        if (selection_.rasterChart && selection_.rasterChart->rasterPage) {
            const auto& chart = *selection_.rasterChart;
            const auto& page = *chart.rasterPage;
            label_ = ui::tr("Raster") + " " + chart.id() + " | " + page.producer;
            if (!page.edition.empty()) label_ += " | " + ui::tr("Edition") + " " + page.edition;
            if (!page.revision.empty()) label_ += " rev " + page.revision;
            if (!page.publicationDate.empty()) label_ += " | Edition date " + page.publicationDate;
            if (!page.notice.empty()) label_ += " | " + ui::tr("Notice") + " " + page.notice;
            label_ += " | Vector queries unavailable";
            return;
        }
        label_ = ui::tr("Chart plane") + " " + location(*selection_.chartPlane);
        if (selection_.rasterCoversChart) label_ += " | NOAA raster covering ENC objects";
        if (selection_.truncated) label_ += " | ENC pick incomplete";
        return;
    }
    const auto position = " (" + std::to_string(index_ + 1) + '/' + std::to_string(count) +
        (selection_.truncated ? "+)" : ")");
    if (index_ < selection_.overlays.size()) {
        const auto& hit = selection_.overlays[index_];
        label_ = ui::tr("Overlay") + " " + std::to_string(hit.id) + position;
        return;
    }
    const auto& hit = selection_.chartFeatures[index_ - selection_.overlays.size()];
    label_ = ui::tr("ENC selected") + position;
#ifdef CHART_API_HAS_FEATURE_DATABASE
    if (inspection_) {
        if (full) label_ += " | " + ui::tr("Inspecting…");
        selectionPosition_ = position;
    }
#endif
    highlight(renderer, OverlayPoint{hit.position});
#ifdef CHART_API_HAS_FEATURE_DATABASE
    if (inspection_) {
        std::optional<InspectionSounding> sounding;
        if (hit.sounding) sounding = InspectionSounding{hit.sounding->position, hit.sounding->encodedDepth, {}};
        requested_ = inspection_->select({hit.generation, hit.ordinal, hit.position, std::move(sounding), {}, !full,
                                           s101Language(ui::language())});
    }
#endif
}

} // namespace chart

namespace chart_api::chart {
struct Inspector::Impl : ::chart::InspectorModel {
    using InspectorModel::InspectorModel;
};
Inspector::Inspector(double tolerance,std::function<void()> wake)
    :impl(std::make_unique<Impl>(tolerance,nullptr,nullptr,std::move(wake))){}
Inspector::Inspector(Rendering& rendering,double tolerance,std::function<void()> wake,bool profile){
    auto& surface=rendering.scene.surface;
    if(!surface)throw std::logic_error("Attach a rendering target before requesting inspections");
    auto workers=surface->inspectionPool();
    impl=std::make_unique<Impl>(tolerance,surface->inspectionBudget(),workers.get(),std::move(wake),profile);
    impl->retain(std::move(workers));
}
Inspector::~Inspector()=default;
void Inspector::select(Presentation& r,Point p,bool finger){impl->select(r,p,finger);}
void Inspector::viewMoved(){impl->viewMoved();}
bool Inspector::track(Presentation& r,Point p){return impl->track(r,p);}
void Inspector::inspect(Presentation& r){impl->inspect(r);}
void Inspector::next(Presentation& r,bool full){impl->next(r,full);}
void Inspector::clear(Presentation& r){impl->clear(r);}
bool Inspector::moreAssociations(){return impl->moreAssociations();}
bool Inspector::hasMoreAssociations() const{return impl->hasMoreAssociations();}
bool Inspector::update(Presentation& r){return impl->update(r);}
const std::string& Inspector::label() const{return impl->label();}
const std::string& Inspector::details() const{return impl->details();}
std::size_t Inspector::count() const{return impl->count();}
}
