/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "charts/feature_store/impl.hpp"
#include "charts/feature_store/writer_queue.hpp"
#include "charts/feature_store/index.hpp"
#include "charts/feature_store/transactions.hpp"
#include "cache/preparation_profile.hpp"
#include "charts/cached_preparation.hpp"

#include <iostream>
#include <syncstream>

namespace chart {

using namespace feature_store_detail;

namespace {

std::optional<FeatureQueryExtent> extentOf(const ChartFeature& feature) {
    if (!feature.bounds) return std::nullopt;
    const auto& bounds = *feature.bounds;
    const FeatureQueryExtent extent{bounds.minX, bounds.minY, bounds.maxX, bounds.maxY};
    if (!validExtent(extent) || extent.west > extent.east) return std::nullopt;
    return extent;
}

// Has a position that is not on the globe. An empty geometry has none at all.
bool misplaced(const ChartFeature& feature) {
    return feature.bounds && !(feature.bounds->minX > feature.bounds->maxX) && !extentOf(feature);
}

struct EncodedRow {
    ChartFeature header;
    Bytes payload;
    std::string name, text;
    std::optional<FeatureQueryExtent> extent;
    std::size_t workspace{};
    std::int64_t wkbBytes{};
    bool searchable{}, shared{};
};

// Callback views are only valid until the next replay step. Copy the compact
// representation for queued writes. Streaming writes borrow the same views.
struct RecordEncoder {
    struct Overflow {};
    Extensions extensions;
    ModelWriter metadata{&extensions}, payload{&extensions};
    serde::Writer packed{packed_geometry::maxBytes}, derived{packed_geometry::maxBytes};
    serde::Writer referenced{packed_geometry::maxBytes}, check{packed_geometry::maxBytes};
    feature_payload::Compressor compressor;
    packed_geometry::EdgeIndex edges;
    Xxh64 order;
    Bytes previous, previousStored, owner;
    std::string text;
    std::int64_t ordinal{};
    bool parent{}, ownerPacked{};
    StoreForms forms;

    // Edge verification buffers keep at most this much between records.
    // Matching a feature with at most this much WKB stays within them and
    // the edge index's point scratch.
    static constexpr std::size_t referenceScratchBytes = 64U << 10;
    // Reserves the heap of matching edges for a larger feature, until its
    // row is written. A refused feature keeps its packed coordinates. Unset,
    // matching is not accounted.
    std::function<std::optional<ResourceReservation>(std::size_t)> reserveReference;

    // Matching holds the points of a line twice, at 16 bytes each, and two
    // buffers of the packed size, which is smaller than the WKB.
    static std::size_t referenceBytes(std::size_t wkb, std::size_t packed) { return 2 * wkb + 2 * packed; }

    // The heap of a streaming encoder beyond its scratch writers.
    static std::size_t streamingBytes() {
        return feature_payload::Compressor::maxHeapBytes() + feature_payload::sharedCompressionBytes() +
               packed_geometry::EdgeIndex::maxHeapBytes() + 2 * referenceScratchBytes;
    }

    RecordEncoder(const DatasetMetadata& meta, StoreForms admitted) : forms(admitted) {
        metadata.byte(feature_model_codec::modelVersion);
        metadata.attributes(meta.sourceAttributes);
    }

    // The heap of the compressor and the edge index.
    std::size_t formBytes() const { return compressor.bytes() + edges.bytes(); }

    void encode(const ChartFeature& record, const auto& consume, bool bounded = false) {
        const auto workspace = fieldWorkspace(record.sourceAttributes) + fieldWorkspace(record.attributes);
        if (bounded && workspace > (128U << 10)) {
            throw Overflow{};
        }
        payload.clear();
        feature_model_codec::writeFields(payload, record);
        order.add(&record.kind, sizeof(record.kind));
        hashPart(order, record.sourceType.text());
        hashPart(order, record.sourceId);
        hashPart(order, record.type.text());
        hashPart(order, std::string_view(record.conversion));
        hashPart(order, record.geometry);
        hashPart(order, payload.data());
        order.add(&record.scaleMinimum, sizeof(record.scaleMinimum));
        order.add(&record.scaleMaximum, sizeof(record.scaleMaximum));
        const std::uint64_t links = record.links.size();
        order.add(&links, sizeof(links));
        for (const auto& link : record.links) {
            order.add(&link.kind, sizeof(link.kind));
            hashPart(order, link.targetLayer.text());
            hashPart(order, link.targetId);
            hashPart(order, link.association.text());
            hashPart(order, link.role.text());
        }
        const bool edge = record.sourceType == "osea:boundary";
        const bool searchable = record.kind != RecordKind::spatial && (!edge || record.type == "Coastline");
        const bool shared = edge && parent && previous == payload.data();
        const auto compressed = packed_geometry::pack(record.geometry, packed, forms.packCollections);
        // Held until the referenced row is written and its buffers trimmed.
        std::optional<ResourceReservation> matching;
        const Bytes* stored = compressed ? &packed.data() : &record.geometry;
        auto wkb = compressed ? static_cast<std::int64_t>(record.geometry.size()) : 0;
        // A shared boundary row points at its owner, so readers can restore
        // its packed coordinates from the owner's. The record order digest
        // still covers the original WKB.
        if (forms.deriveBoundaries && shared && compressed && ownerPacked &&
            packed_geometry::derive(packed.data(), owner, derived)) {
            stored = &derived.data();
            wkb = -wkb;
        } else if (forms.compress && compressed) {
            // S-57 cells list their spatial records before the features
            // assembled from them.
            if (record.kind == RecordKind::spatial) edges.add(ordinal, packed.data());
            else if (record.kind == RecordKind::feature && admitReference(record.geometry.size(), matching) &&
                     edges.reference(packed.data(), ordinal, referenced, check))
                stored = &referenced.data();
            if (check.data().capacity() > referenceScratchBytes) check = serde::Writer(packed_geometry::maxBytes);
        }
        // A shared row stores no payload. Its search digest covers the
        // owner's stored payload, which readers use in its place.
        const auto dictionary = feature_payload::dictionaryFor(record.sourceType.text());
        const feature_model_codec::View storedPayload = shared ? feature_model_codec::View(previousStored)
            : forms.compress ? compressor.store(payload.data(), dictionary)
                             : feature_model_codec::View(payload.data());
        parent = !edge && record.sourceType.starts_with("osea:") && payload.data().size() <= 64 * 1024;
        if (parent) {
            previous = payload.data();
            previousStored.assign(storedPayload.begin(), storedPayload.end());
        }
        // Readers derive a boundary from the owner's stored packed geometry.
        ownerPacked = forms.deriveBoundaries && parent && compressed && stored == &packed.data() &&
            packed.data().size() <= packed_geometry::maxOwnerBytes;
        if (ownerPacked) owner = packed.data();
        const auto name = searchable ? nameOf(record) : std::string_view{};
        if (searchable) indexText(record, text);
        else text.clear();
        const auto extent = searchable ? extentOf(record) : std::nullopt;
        consume(record, storedPayload, *stored, wkb, workspace, searchable, shared, name, text, extent);
        if (text.capacity() > 64 * 1024) std::string{}.swap(text);
        if (referenced.data().capacity() > referenceScratchBytes) referenced = serde::Writer(packed_geometry::maxBytes);
        ++ordinal;
    }

private:
    bool admitReference(std::size_t wkb, std::optional<ResourceReservation>& matching) const {
        if (wkb <= referenceScratchBytes || !reserveReference) return true;
        matching = reserveReference(referenceBytes(wkb, packed.data().size()));
        return matching.has_value();
    }
};

struct EncodedCell {
    static constexpr std::size_t budget = encodedCellBytes;
    using Overflow = RecordEncoder::Overflow;
    static const DatasetMetadata& checked(const DatasetMetadata& meta) {
        if (fieldWorkspace(meta.sourceAttributes) > budget) throw Overflow{};
        return meta;
    }
    RecordEncoder encoder;
    std::deque<EncodedRow> rows;
    EncodedCell(const ChartRecordSource& source, std::stop_token stop, ResourceReservation* reservation,
                StoreForms forms)
        : encoder(checked(source.metadata), forms) {
        // Leave room for the bounded extension dictionary and scratch.
        std::size_t remaining = budget - (256U << 10);
        if (encoder.metadata.data().capacity() > remaining) throw Overflow{};
        remaining -= encoder.metadata.data().capacity();
        // The compressor uses dictionaries shared by the process.
        if (forms.compress) {
            const auto shared = feature_payload::sharedCompressionBytes();
            if (shared > remaining) throw Overflow{};
            remaining -= shared;
        }
        std::size_t formBytes = 0, packing = 0;
        // Matching edges for a large feature grows the cell's reservation
        // beyond its packing in the same way.
        if (reservation && forms.compress) {
            encoder.reserveReference = [&](std::size_t bytes) -> std::optional<ResourceReservation> {
                const auto required = budget + packing + bytes;
                if (required > reservation->bytes() && !reservation->tryGrow(required - reservation->bytes()))
                    return std::nullopt;
                return ResourceReservation{};
            };
        }
        source.replay([&](const ChartFeature& record) {
            checkStop(stop);
            // Dense coastlines often compress to a small row. Account for
            // vector growth during packing separately from the queued rows.
            // Deriving the next boundary needs about twice this record's WKB
            // size if it is the owner, which the same growth covers.
            const auto size = record.geometry.size();
            if (size > packed_geometry::maxBytes) throw Overflow{};
            packing = reservation && size > (64U << 10) ? 2 * std::bit_ceil(size) : 0;
            if (packing) {
                const auto required = budget + packing;
                if (required > reservation->bytes() && !reservation->tryGrow(required - reservation->bytes())) {
                    throw Overflow{};
                }
            }
            encoder.encode(record, [&](const ChartFeature& r, feature_model_codec::View payload, const Bytes& geometry,
                                       std::int64_t wkb, std::size_t workspace, bool searchable, bool shared,
                                       std::string_view name, const std::string& text, const auto& extent) {
                auto bytes = sizeof(EncodedRow) + 128 + r.sourceId.size() + r.type.size() + r.sourceType.size() +
                    std::string_view(r.conversion).size() + payload.size() + geometry.size() + name.size() + text.size();
                for (const auto& link : r.links)
                    bytes += sizeof(FeatureLink) + link.targetId.size() + link.targetLayer.size() +
                             link.association.size() + link.role.size();
                // The compression context and edge index grow with the cell.
                const auto heap = encoder.formBytes();
                if (heap > formBytes) bytes += heap - formBytes;
                formBytes = std::max(formBytes, heap);
                if (bytes > remaining) throw Overflow{};
                remaining -= bytes;
                auto& row = rows.emplace_back();
                auto& h = row.header;
                h.kind = r.kind;
                h.sourceId = r.sourceId;
                h.type = r.type;
                h.sourceType = r.sourceType;
                h.conversion = r.conversion;
                h.links = r.links;
                h.bounds = r.bounds;
                h.scaleMinimum = r.scaleMinimum;
                h.scaleMaximum = r.scaleMaximum;
                h.geometry = geometry;
                row.payload.assign(payload.begin(), payload.end());
                row.name = name;
                row.text = text;
                row.extent = extent;
                row.workspace = workspace;
                row.wkbBytes = wkb;
                row.searchable = searchable;
                row.shared = shared;
            }, true);
        });
        encoder.reserveReference = nullptr;
        // Only the dictionary, metadata and order hash are needed by persist.
        encoder.payload = ModelWriter(&encoder.extensions);
        encoder.packed = serde::Writer(packed_geometry::maxBytes);
        encoder.derived = serde::Writer(packed_geometry::maxBytes);
        encoder.referenced = serde::Writer(packed_geometry::maxBytes);
        encoder.check = serde::Writer(packed_geometry::maxBytes);
        encoder.edges.clear();
        encoder.compressor.release();
        Bytes{}.swap(encoder.previous);
        Bytes{}.swap(encoder.previousStored);
        Bytes{}.swap(encoder.owner);
        std::string{}.swap(encoder.text);
        if (reservation) reservation->shrink(budget);
    }
};

// All shards of one store share this gate. Acquire after the shard mutex
// so waiting for a busy shard never consumes another shard's slot.
struct WriterSlot {
    WriterGate* gate;
    bool profile;
    WriterSlot(WriterGate* limit, bool measure) : gate(limit), profile(measure) {
        if (gate) {
            prep::Timer timer(prep::writerWait);
            gate->acquire();
        }
        if (profile) {
            const auto running = ++prep::active;
            auto peak = prep::peak.load();
            while (peak < running && !prep::peak.compare_exchange_weak(peak, running)) {}
        }
    }
    ~WriterSlot() {
        if (profile) --prep::active;
        if (gate) gate->release();
    }
};
} // namespace

void FeatureStore::replace(std::string_view source, std::string_view member, std::string_view fingerprint,
                           const ChartDataset& dataset, std::stop_token stop) {
    write({std::string(source), std::string(member), std::string(fingerprint)}, chartRecords(dataset), false, stop);
}

void FeatureStore::stage(const DatasetVersionRef& version, const ChartDataset& dataset, std::stop_token stop) {
    stage(version, chartRecords(dataset), stop);
}

FeatureStore::StageResult FeatureStore::stage(const DatasetVersionRef& version, const ChartRecordSource& source,
                                             std::stop_token stop, const WhileQueued& work) {
    return write(version, source, true, stop, false, work);
}

FeatureStore::StageResult FeatureStore::write(const DatasetVersionRef& version, const ChartRecordSource& records,
                                             bool managed, std::stop_token stop, bool grouped, const WhileQueued& work) {
    checkStop(stop);
    if (!shards_.empty()) {
        auto& shard = route(version.source, version.member, true);
        {
            // Another connection may have added this route without a sync.
            const std::lock_guard lock(impl_->mutex);
            impl_->unsynced = true;
        }
        return shard.write(version, records, managed, stop, grouped, work);
    }
    using Clock = std::chrono::steady_clock;
    const bool profile = impl_->profile;
    const auto now = [profile] { return profile ? Clock::now() : Clock::time_point{}; };
    const auto ns = [&](Clock::time_point start) {
        return std::chrono::duration_cast<std::chrono::nanoseconds>(now() - start).count();
    };
    std::optional<EncodedCell> prepared;
    std::optional<ResourceReservation> reservation;
    if (managed && impl_->writer) {
        const auto start = now();
        if (impl_->resources) reservation = impl_->resources->tryReserve(ResourceKind::preparation, EncodedCell::budget);
        if (!impl_->resources || reservation) {
            try {
                prepared.emplace(records, stop, reservation ? &*reservation : nullptr, impl_->admitted);
            } catch (const EncodedCell::Overflow&) {
                reservation.reset();
            }
        }
        if (profile) impl_->encodeNs += ns(start);
    }
    const auto queued = now();
    const auto persist = [&]() -> StageResult {
        const std::lock_guard lock(impl_->mutex);
        WriterSlot slot(impl_->gate.get(), profile && prep::enabled);
        checkStop(stop);
        const auto started = now();
        if (profile) impl_->queueNs += ns(queued);
        if (managed && !impl_->attached) throw std::logic_error("Bind a generation inventory before staging charts");
        const auto& [source, member, fingerprint] = version;
        auto* db = impl_->database.get();
        std::optional<Transaction> transaction;
        std::optional<SharedCell<Impl>> cell;
        const auto release = [&] {
            if (transaction) transaction->commit();
            if (impl_->relaxed) impl_->unsynced = true;
            if (cell) cell->release();
        };
        if (grouped) {
            if (!impl_->initialImport || sqlite3_get_autocommit(db))
                throw std::runtime_error("Initial feature transaction aborted");
        } else if (impl_->deferred) {
            cell.emplace(*impl_, prepared.has_value());
        } else {
            transaction.emplace(db, false);
        }
        // Start the main WAL write before reading completeness. BEGIN IMMEDIATE
        // would also reserve a writer on the attached inventory during indexing.
        if (transaction) execute(db, "UPDATE main.dataset SET managed=managed WHERE 0");
        if (generationOrder(db, source, member, fingerprint)) {
            if (managed) {
                // Adopt standalone rows without hiding previously visible data
                // while the first inventory head is being prepared.
                const Statement adopt(db, "UPDATE dataset SET managed=2 WHERE managed=0 AND "
                                          "source=?1 AND member=?2 AND fingerprint=?3");
                adopt.bind(1, source);
                adopt.bind(2, member);
                adopt.bind(3, fingerprint);
                adopt.run();
                checkStop(stop);
                release();
                impl_->unsynced = true;
            }
            return StageResult::retained;
        }
        if (!managed) {
            if (impl_->attached) throw std::logic_error("Direct replacement is unavailable for a generation-managed index");
            removeDatasets(db, impl_->forms, "SELECT id FROM dataset WHERE source=?1 AND member=?2 AND managed=0",
                           {source, member}, stop);
        }
        const Statement insertDataset(db, R"sql(
            INSERT INTO dataset (source, member, fingerprint, cell, standard, edition, update_number, producer,
                horizontal_crs, depth_units, elevation_units, depth_datum, elevation_datum, compilation_scale,
                usage_band, source_attributes, managed, attribute_workspace)
            VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9, ?10, ?11, ?12, ?13, ?14, ?15, ?16, ?17, ?18)
        )sql", &impl_->statements);
        const auto& meta = records.metadata;
        insertDataset.bind(1, source);
        insertDataset.bind(2, member);
        insertDataset.bind(3, fingerprint);
        insertDataset.bind(4, meta.cell);
        insertDataset.bindSymbol(5, meta.standard == EncStandard::s101 ? "S-101" : "S-57");
        insertDataset.bind(6, meta.edition);
        insertDataset.bind(7, meta.update);
        insertDataset.bind(8, meta.producer);
        insertDataset.bindSymbol(9, meta.horizontalCrs);
        insertDataset.bindSymbol(10, meta.depthUnits);
        insertDataset.bindSymbol(11, meta.elevationUnits);
        insertDataset.bindSymbol(12, meta.depthDatum);
        insertDataset.bindSymbol(13, meta.elevationDatum);
        insertDataset.bind(14, static_cast<sqlite3_int64>(meta.compilationScale));
        insertDataset.bind(15, static_cast<sqlite3_int64>(meta.usageBand));
        // A streamed cell compresses only if its encoder heap fits now. Its
        // rows are valid in their plain forms too.
        std::optional<ResourceReservation> encoding;
        std::optional<RecordEncoder> streaming;
        if (!prepared) {
            auto forms = impl_->admitted;
            if (forms.compress && impl_->resources) {
                encoding = impl_->resources->tryReserve(ResourceKind::preparation, RecordEncoder::streamingBytes());
                forms.compress = encoding.has_value();
            }
            streaming.emplace(meta, forms);
            if (forms.compress && impl_->resources) {
                streaming->reserveReference = [resources = impl_->resources](std::size_t bytes) {
                    return resources->tryReserve(ResourceKind::preparation, bytes);
                };
            }
        }
        auto& encoder = prepared ? prepared->encoder : *streaming;
        auto& extensions = encoder.extensions;
        insertDataset.bind(16, encoder.metadata.data());
        insertDataset.bind(18, static_cast<sqlite3_int64>(fieldWorkspace(meta.sourceAttributes)));
        insertDataset.bind(17, static_cast<sqlite3_int64>(managed));
        insertDataset.run();
        const auto datasetId = sqlite3_last_insert_rowid(db);
        const Statement insertRecord(db, R"sql(
            INSERT INTO dataset_record (dataset_id, ordinal, record_kind, source_id, source_type, type, conversion,
                name, west, south, east, north, scale_minimum, scale_maximum, workspace, header_bytes, owner, payload, geometry, wkb_bytes)
            VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9, ?10, ?11, ?12, ?13, ?14, ?15, ?16, ?17, ?18, ?19, ?20)
        )sql", &impl_->statements);
        const Statement insertLink(db, R"sql(
            INSERT INTO dataset_link (dataset_id, record_ordinal, ordinal, target_kind, target_layer, target_id,
                association, role) VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8)
        )sql", &impl_->statements);
        const Statement insertExtent(db, "INSERT INTO feature_extent VALUES (?1, ?2, ?3, ?4, ?5)", &impl_->statements);
        const Statement insertText(db, "INSERT INTO feature_text(rowid, type, source_type, name, attributes) "
                                       "VALUES (?1, ?2, ?3, ?4, ?5)", &impl_->statements);
        const auto place = [&](sqlite3_int64 id, const FeatureQueryExtent& extent) {
            const auto begin = now();
            insertExtent.bind(1, id);
            insertExtent.bind(2, extent.west);
            insertExtent.bind(3, extent.east);
            insertExtent.bind(4, extent.south);
            insertExtent.bind(5, extent.north);
            insertExtent.run();
            if (profile) impl_->spatialNs += ns(begin);
        };
        // A misplaced object can be anywhere on its chart.
        std::vector<sqlite3_int64> anywhere;
        std::optional<FeatureQueryExtent> area;
        Xxh64 search;
        sqlite3_int64 parentId = 0, ordinal = 0;
        const auto insert = [&](const ChartFeature& record, feature_model_codec::View payload, const Bytes& geometry,
                                std::int64_t wkb, std::size_t workspace, bool searchable, bool shared,
                                std::string_view name, const std::string& text, const auto& extent) {
            checkStop(stop);
            if (ordinal == std::numeric_limits<sqlite3_int64>::max() || (wkb < 0 && !shared)) invalidModel();
            insertRecord.bind(1, datasetId);
            insertRecord.bind(2, ordinal);
            insertRecord.bind(3, static_cast<sqlite3_int64>(record.kind));
            insertRecord.bindId(4, record.kind, record.sourceId);
            insertRecord.bindSymbol(5, record.sourceType);
            insertRecord.bindSymbol(6, record.type);
            insertRecord.bindSymbol(7, record.conversion);

            if (searchable) insertRecord.bind(8, name);
            if (record.bounds) {
                insertRecord.bindExact(9, record.bounds->minX);
                insertRecord.bindExact(10, record.bounds->minY);
                insertRecord.bindExact(11, record.bounds->maxX);
                insertRecord.bindExact(12, record.bounds->maxY);
            }
            insertRecord.bindExact(13, record.scaleMinimum);
            insertRecord.bindExact(14, record.scaleMaximum);
            insertRecord.bind(15, static_cast<sqlite3_int64>(workspace));
            insertRecord.bind(16, static_cast<sqlite3_int64>(record.sourceId.size() + record.sourceType.text().size() +
                record.type.text().size() + std::string_view(record.conversion).size()));
            if (shared) insertRecord.bind(17, parentId);
            else insertRecord.bind(18, payload);
            if (wkb) insertRecord.bind(20, static_cast<sqlite3_int64>(wkb));
            insertRecord.runWithGeometry(19, geometry);
            const auto id = sqlite3_last_insert_rowid(db);
            parentId = id;
            if (searchable) {
                if (extent) {
                    place(id, *extent);
                    if (!area) area = *extent;
                    area = {std::min(area->west, extent->west), std::min(area->south, extent->south),
                            std::max(area->east, extent->east), std::max(area->north, extent->north)};
                } else if (misplaced(record)) {
                    anywhere.push_back(id);
                }
                hashSearchRow(search, id, record.type, record.sourceType, name, payload, workspace);
                const auto begin = now();
                insertText.bind(1, id);
                insertText.bind(2, record.type);
                insertText.bind(3, record.sourceType);
                insertText.bind(4, name);
                insertText.bind(5, text);
                insertText.run();
                if (profile) impl_->textNs += ns(begin);
            }
            for (std::size_t linkOrdinal = 0; linkOrdinal < record.links.size(); ++linkOrdinal) {
                checkStop(stop);
                const auto& link = record.links[linkOrdinal];
                insertLink.bind(1, datasetId);
                insertLink.bind(2, ordinal);
                insertLink.bind(3, static_cast<sqlite3_int64>(linkOrdinal));
                insertLink.bind(4, static_cast<sqlite3_int64>(link.kind));
                insertLink.bindSymbol(5, link.targetLayer);
                insertLink.bindId(6, link.kind, link.targetId);
                insertLink.bindSymbol(7, link.association);
                insertLink.bindSymbol(8, link.role);
                insertLink.run();
            }
            ++ordinal;
        };
        if (prepared) {
            for (const auto& row : prepared->rows)
                insert(row.header, row.payload, row.header.geometry, row.wkbBytes, row.workspace,
                       row.searchable, row.shared, row.name, row.text, row.extent);
        } else {
            records.replay([&](const ChartFeature& record) {
                checkStop(stop);
                encoder.encode(record, insert);
            });
        }
        checkStop(stop);
        if (area && !anywhere.empty()) {
            for (const auto id : anywhere) place(id, *area);
            std::osyncstream(std::cerr) << meta.cell << ": " << anywhere.size()
                << " object(s) with an impossible position. Routes on this chart can be refused\n";
        }
        hashPart(encoder.order, extensions.data());
        hashPart(search, extensions.data());
        const Statement count(db, "UPDATE dataset SET record_count=?2, extensions=?3, record_order=?4, "
                                  "search_digest=?5 WHERE id=?1", &impl_->statements);
        count.bind(1, datasetId);
        count.bind(2, ordinal);
        if (extensions.data().empty()) count.bindNull(3);
        else count.bind(3, extensions.data());
        count.bind(4, std::bit_cast<sqlite3_int64>(encoder.order.value()));
        count.bind(5, std::bit_cast<sqlite3_int64>(search.value()));
        count.run();
        if (profile) {
            if (prepared) ++impl_->encoded;
            else ++impl_->streamed;
            impl_->writeNs += ns(started);
        }
        if (transaction || cell) {
            const auto start = now();
            prep::Timer commitTimer(prep::commit);
            release();
            if (profile) impl_->commitNs += ns(start);
        }
        return StageResult::written;
    };
    // Future completion is the lifetime and error boundary for both group
    // rollback and the caller's mesh publication.
    if (prepared) return impl_->writer->submit(std::packaged_task<StageResult()>(persist), stop, work);
    return persist();
}

} // namespace chart
