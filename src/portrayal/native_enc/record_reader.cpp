/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "portrayal/native_enc/detail.hpp"

#include <map>

namespace chart {

namespace native_enc_detail {

// Historical Sylt track samples can be centimetres apart. Select the
// shallowest observation per fixed ~20 m bin within each survey group.
// Only the transient portrayal geometry changes. The source record and
// spatial queries retain the original multipoint and its full Z values.
static void selectSurveyLabels(OGRFeature& feature) {
    const auto* geometry = feature.GetGeometryRef();
    if (!geometry || wkbFlatten(geometry->getGeometryType()) != wkbMultiPoint) return;
    std::map<std::pair<int,int>, const OGRPoint*> bins;
    for (const auto* point : *geometry->toMultiPoint()) {
        const auto key = std::pair{int(std::floor(point->getX()*3200)),
                                   int(std::floor(point->getY()*5500))};
        auto& best = bins[key];
        if (!best || point->getZ() < best->getZ()) best = point;
    }
    OGRMultiPoint labels;
    for (const auto& entry : bins)
        if (labels.addGeometry(entry.second) != OGRERR_NONE)
            throw std::runtime_error("Cannot prepare OSEA survey labels");
    if (feature.SetGeometry(&labels) != OGRERR_NONE)
        throw std::runtime_error("Cannot set OSEA survey labels");
}

bool drawable_layer(std::string_view name) {
    return !name.empty() && name != "DSID" && name != "IsolatedNode" && name != "ConnectedNode" &&
        name != "Edge" && name != "Face" && !name.starts_with("M_") && !name.starts_with("$");
}

bool SectorLightRelationships::considers(std::string_view acronym) {
    // S-57 UOC §12.1 allows a LIGHTS record itself to be the master when
    // the underlying structure is unknown. Other aid structures may be
    // point, curve or surface features.
    constexpr std::array<std::string_view, 20> structures{
        "BRIDGE", "BUISGL", "CRANES", "DAYMAR", "FLODOC", "FORSTC", "FSHFAC", "HULKES",
        "LITFLT", "LITVES", "LNDMRK", "MORFAC", "OFSPLF", "PILPNT", "PONTON", "PYLONS",
        "OBSTRN", "SILTNK", "SLCONS", "WRECKS",
    };
    return acronym == "C_AGGR" || equipment(acronym) || acronym.starts_with("BOY") ||
        acronym.starts_with("BCN") || std::ranges::find(structures, acronym) != structures.end();
}

void SectorLightRelationships::observe(std::string_view acronym, const OGRFeature& feature) {
    if (!considers(acronym)) return;
    const bool collection = acronym == "C_AGGR";
    const bool light = acronym == "LIGHTS";
    const std::string_view owner = text_field(feature, "LNAM");
    if (owner.empty()) return;
    const auto referencesIndex = feature.GetFieldIndex("LNAM_REFS");
    const auto rolesIndex = feature.GetFieldIndex("FFPT_RIND");
    if (referencesIndex < 0 || rolesIndex < 0) return;
    const auto* references = feature.GetFieldAsStringList(referencesIndex);
    int count{};
    const auto* roles = feature.GetFieldAsIntegerList(rolesIndex, &count);
    if (count == 0 || CSLCount(references) != count) return;
    const auto expected = collection ? 3 : 2;
    if (!std::ranges::all_of(std::span(roles, static_cast<std::size_t>(count)),
                             [expected](int role) { return role == expected; })) {
        return;
    }
    for (int i = 0; i < count; ++i) {
        if (*references[i] != '\0' && references[i] != owner) assign(collection, references[i], owner);
    }
    if (light) assign(false, owner, owner);
}

void SectorLightRelationships::apply(std::span<EncPoint> points, std::string_view cell) const {
    for (auto& point : points) {
        if (!equipment(point.acronym)) continue;
        const auto field = [&](std::string_view name) -> std::string_view {
            const auto it = std::ranges::find(point.attributes, name,
                                               &std::pair<std::string, std::string>::first);
            return it == point.attributes.end() ? std::string_view{} : it->second;
        };
        const auto id = field("LNAM");
        const auto structure = owner(false, id);
        if (!structure || structure->empty()) continue;
        if (*structure != id) point.attributes.emplace_back("PORTRAYAL_ASSOCIATED_SUPPORT", *structure);
        const auto node = field("PORTRAYAL_LIGHT_NODE");
        if (node.empty()) continue;
        const auto range = owner(true, id);
        if (range && range->empty()) continue;
        auto key = std::string(cell) + '/' + *structure + '/' + std::string(node);
        if (range) key += '/' + *range;
        point.attributes.emplace_back("PORTRAYAL_SECTOR_GROUP", std::move(key));
    }
}

void SectorLightRelationships::assign(bool range, std::string_view member, std::string_view owner) {
    if (topology_) {
        topology_->addSectorOwner(range, member, owner);
        return;
    }
    auto& associations = range ? ranges_ : structures_;
    const auto [found, inserted] = associations.try_emplace(std::string(member), owner);
    // More than one master or range is ambiguous. Retain an empty marker
    // so further references cannot resolve the conflict by read order.
    if (!inserted && found->second != owner) found->second.clear();
}

std::optional<std::string> SectorLightRelationships::owner(bool range, std::string_view member) const {
    if (topology_) return topology_->sectorOwner(range, member);
    const auto& associations = range ? ranges_ : structures_;
    const auto found = associations.find(std::string(member));
    return found == associations.end() ? std::nullopt : std::optional(found->second);
}

std::pair<EncOrigin, std::optional<double>> scanEncRecords(const ChartRecordSource& source,
                                                          std::optional<EncOrigin> origin,
                                                          const PortrayalSettings& settings, std::stop_token stop) {
    const auto requested = settings.safety_contour;
    std::optional<FeatureBounds> coverage, drawable;
    const auto inland24 = inlandEncProfileVersion(source.metadata) == "2.4";
    double best = std::numeric_limits<double>::infinity();
    source.replayKind(RecordKind::feature, [&](const ChartFeature& object, std::size_t) {
        if (stop.stop_requested()) throw std::runtime_error("ENC portrayal canceled");
        if (!origin && object.bounds) {
            const auto acronym = portrayalAcronym(object, source.metadata.standard, inland24);
            if (!coverage && acronym == "M_COVR") {
                const auto* category = featureAttribute(object.sourceAttributes, "CATCOV");
                if (!category || attributeText(*category) != "2") coverage = object.bounds;
            } else if (!drawable && drawable_layer(acronym)) {
                drawable = object.bounds;
            }
        }
        // Community evaluation contours cannot define the navigational safety contour.
        if (object.type != "DepthContour" || object.sourceType == "osea:DepthContour" ||
            object.geometry.empty() || best == requested) return;
        const auto* attribute = featureAttribute(object.attributes, "valueOfDepthContour");
        if (!attribute) return;
        double depth{};
        if (const auto* real = std::get_if<double>(attribute)) depth = *real;
        else if (const auto* integer = std::get_if<std::int64_t>(attribute)) depth = *integer;
        else return;
        if (depth >= requested && depth < best && (!settings.date_range ||
            visible_on_dates(*makePortrayalRecord(object, source.metadata.standard), settings.date_range))) best = depth;
    }, [&](std::string_view, std::string_view type) {
        // Once the origin is known, only contour records can affect this pass.
        return (!origin && !coverage) || (best != requested && type == "DepthContour");
    });
    if (!origin) {
        const auto bounds = coverage ? coverage : drawable;
        if (!bounds) throw std::runtime_error("The ENC cell contains no geographic geometry");
        origin = EncOrigin{bounds->maxX - bounds->minX > 180 ? bounds->maxX : (bounds->minX + bounds->maxX) / 2,
                           (bounds->minY + bounds->maxY) / 2};
    }
    return {*origin, std::isfinite(best) ? std::optional{best} : std::nullopt};
}

EncScene readEncodedRecords(GDALDataset* input, EncCellLayout* layout, const Chart1Patterns* patterns,
                            const PortrayalSettings& settings, bool feature_info, const ChartRecordSource& records,
                            std::stop_token stop, const EncSceneConsumer* output ,
                            const std::filesystem::path& workspace, AreaGeometryCache* areaGeometry) {
    const auto standard = records.metadata.standard;
    const auto& cell_id = records.metadata.cell;
    const auto s57 = standard == EncStandard::s57;
    const auto [origin, contour] = scanEncRecords(records, layout ? layout->origin : std::nullopt, settings, stop);
    const auto safety_contour = contour.value_or(settings.safety_contour);
    const auto scale = records.metadata.compilationScale;
    const auto inland = isInlandEnc(records.metadata);
    const auto inland24 = inlandEncProfileVersion(records.metadata) == "2.4";
    const auto displayBand = inland || (!s57 && records.metadata.usageBand == 0)
        ? (scale ? chartBandForScale(scale) : 0U) : records.metadata.usageBand;
    const auto metres_per_mm = scale >= 1000 ? scale / 1000.0 : default_metres_per_mm;
    // A coarse Inland ENC compilation scale such as 1:1,000,000 would turn
    // narrow strokes into hundreds of map metres. Use the existing fallback
    // display scale as the upper bound for their stroke and pattern sizes.
    const auto line_metres_per_mm = inland && !settings.chart_one
        ? std::min(metres_per_mm, default_metres_per_mm) : metres_per_mm;
    if (layout) {
        layout->origin = origin;
        layout->data_coverage.clear();
        layout->no_data_coverage.clear();
        layout->metres_per_mm = metres_per_mm;
        layout->usage_band = displayBand;
        layout->safety = {settings.safety_depth, settings.safety_contour, contour};
    }
    if (output && output->begin) output->begin(origin, metres_per_mm, displayBand);
    if (safety_contour != settings.safety_contour) {
        std::clog << cell_id << " uses the next deeper safety contour " << safety_contour
                  << " m (requested " << settings.safety_contour << " m)\n";
    }
    if (patterns && patterns->geometry_portrayal) {
        patterns->geometry_portrayal->set_safety_contour(safety_contour);
    }
    const auto approximate_edges = input && s57 && patterns && patterns->geometry_portrayal
        ? index_approximate_edges(*input) : ApproximateEdges{};
    const auto node_qualities = input && s57 && patterns ? index_node_qualities(*input) : NodeQualities{};
    std::unique_ptr<EncTopology> topology;
    if (output && s57) topology = std::make_unique<EncTopology>(records, workspace, safety_contour, stop);
    SectorLightRelationships light_relationships(topology.get());
    std::optional<EncSceneConsumer> stream;
    if (output) {
        stream = *output;
        stream->point = [&](EncPoint point) {
            if (s57) light_relationships.apply(std::span(&point, 1), cell_id);
            output->point(std::move(point));
        };
        if (output->deferredPoint) {
            stream->deferredPoint = [&](EncPoint point) {
                if (s57) light_relationships.apply(std::span(&point, 1), cell_id);
                output->deferredPoint(std::move(point));
            };
        }
    }
    GeometryReader reader(Projection(origin.longitude, origin.latitude), layout, patterns, metres_per_mm, line_metres_per_mm,
                          settings, safety_contour, approximate_edges, node_qualities,
                          stream ? &*stream : nullptr, workspace, topology.get(), stop, areaGeometry, origin);
    if (input && s57 && input->GetLayerByName("NEWOBJ")) {
        if (auto* systems = input->GetLayerByName("M_NSYS")) {
            reader.read_buoyage_systems(*systems);
        }
    }
    const bool quality_examples = settings.chart_one && cell_id == "AA5C1HIO";
    const bool data_quality = settings.data_quality.value_or(quality_examples);
    auto* systems = input && s57 && settings.chart_one ? input->GetLayerByName("M_NSYS") : nullptr;
    if (output) {
        records.replayKind(RecordKind::feature, [&](const ChartFeature& object, std::size_t) {
            if (stop.stop_requested()) throw std::runtime_error("ENC portrayal canceled");
            const auto acronym = portrayalAcronym(object, standard, inland24);
            const bool depths = acronym == "DEPARE" && !object.sourceType.starts_with("osea:");
            const bool lights = s57 && SectorLightRelationships::considers(acronym);
            if (!depths && !lights) return;
            const auto feature = makePortrayalRecord(object, standard, input);
            if (!visible_on_dates(*feature, settings.date_range)) return;
            if (depths) reader.indexDepthAreas(*feature);
            if (lights) light_relationships.observe(acronym, *feature);
        }, [&](std::string_view source, std::string_view type) {
            // Inland features can depend on the numeric OBJL attribute.
            if (s57) return inland || source == "DEPARE" || type == "DepthArea" ||
                            SectorLightRelationships::considers(source);
            return s101FeatureAcronym(type) == "DEPARE";
        });
        reader.completeDepthIndex();
    }
    const bool chart1Metadata = settings.chart_one &&
        (systems ? systems->GetFeatureCount() > 1 : topology && topology->buoyageAreaCount() > 1);
    PortrayalRejections rejected;
    ChartClassFilter select;
    if (output && !s57 && !feature_info && !settings.date_range) {
        // Building boundaries remain in the inspection index. The footprint
        // supplies the fill, and no separate stroke is drawn for these lines.
        select = [](std::string_view source, std::string_view type) {
            return source != "osea:boundary" || type != "Building";
        };
    }
    records.replayKind(RecordKind::feature, [&](const ChartFeature& object, std::size_t ordinal) {
        if (stop.stop_requested()) throw std::runtime_error("ENC portrayal canceled");
        if (ordinal > std::numeric_limits<std::uint32_t>::max()) {
            throw std::runtime_error("ENC dataset has too many records for portrayal");
        }
        const auto sourceRecord = static_cast<std::uint32_t>(ordinal);
        if (object.sourceType == "osea:QualityOfSurvey") return; // Inspection and spatial metadata only.
        const auto acronym = portrayalAcronym(object, standard, inland24);
        if (acronym != "M_COVR" && acronym != "M_QUAL" && !drawable_layer(acronym) &&
            !(chart1Metadata && acronym == "M_NSYS")) {
            return;
        }
        const auto feature = makePortrayalRecord(object, standard, input);
        if (acronym == "M_COVR") {
            if (const auto* geometry = feature->GetGeometryRef()) {
                const auto category = number(*feature, "CATCOV").value_or(1);
                reader.include_coverage(*geometry, static_cast<int>(category));
            }
            return;
        }
        if (!visible_on_dates(*feature, settings.date_range)) {
            ++rejected.date;
            return;
        }
        if (!output && s57) light_relationships.observe(acronym, *feature);
        const auto* geometry = feature->GetGeometryRef();
        const bool paper_isogon = settings.paper_isogonics && acronym == "MAGVAR" &&
            geometry && geometry->getDimension() == 1 &&
            std::abs(number(*feature, "VALMAG").value_or(181)) <= 180;
        if (feature_info || paper_isogon) {
            reader.inspect(cell_id, acronym, *feature, paper_isogon);
        }
        if (object.sourceType == "osea:Sounding") {
            const auto* dataset = featureAttribute(object.sourceAttributes,"osea:dataset");
            if (dataset && attributeText(*dataset) == "PANGAEA.898407") selectSurveyLabels(*feature);
        }
        if (!paper_isogon) {
            if (acronym == "M_QUAL" && !data_quality) ++rejected.category;
            else reader.read(acronym, *feature, object, standard, sourceRecord);
        }
    }, select);
    if (s57 && patterns) {
        const auto emit = [&](const OGRLineString& edge, bool dashed) {
            if (stop.stop_requested()) throw std::runtime_error("ENC portrayal canceled");
            reader.add_safety_boundary(edge, dashed);
        };
        if (topology) topology->safetyBoundaries(emit, stop);
        else for_each_safety_boundary(*input, safety_contour, emit);
    }
    auto scene = std::move(reader).finish(stop);
    if (!output) light_relationships.apply(scene.points, cell_id);
    scene.rejected = rejected;
    scene.inland = inland;
    scene.usage_band = static_cast<std::uint8_t>(std::min(displayBand, 6U));
    scene.origin = origin;
    scene.compilation_scale = static_cast<float>(metres_per_mm * 1000.0);
    return scene;
}

} // namespace native_enc_detail

} // namespace chart
