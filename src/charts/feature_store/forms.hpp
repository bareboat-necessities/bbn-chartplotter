/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "charts/feature_store/statement.hpp"
#include "charts/feature_payload.hpp"
#include "enc/packed_geometry.hpp"
#include "scheduler/resource_manager.hpp"
#include <algorithm>

namespace chart::feature_store_detail {

using feature_model_codec::Bytes;
using feature_model_codec::ModelReader;
using feature_model_codec::ModelWriter;
using feature_model_codec::Extensions;
using feature_model_codec::ExtensionView;
using feature_model_codec::fieldWorkspace;

RecordKind recordKind(sqlite3_int64 value);

// Reads the stored payload and geometry forms that need more than their own
// column. The forms of a connection serve one operation at a time. The first
// compressed payload charges the decompressor to `charge`.
class StoredForms {
public:
    // The decompressor is charged as decompression memory, the edge cache to
    // the connection's `cache` reservation.
    explicit StoredForms(ResourceManager* resources = nullptr, ResourceReservation* cache = nullptr)
        : resources_(resources), charge_(cache) {}

    // While a scope reads many records from one read snapshot, keep the
    // edges they reference. Dataset IDs can be reused after the snapshot.
    class EdgeScope {
    public:
        explicit EdgeScope(StoredForms& forms) : forms_(forms.caching_ ? nullptr : &forms) {
            if (forms_) forms_->caching_ = true;
        }
        EdgeScope(const EdgeScope&) = delete;
        EdgeScope& operator=(const EdgeScope&) = delete;
        ~EdgeScope() {
            if (forms_) forms_->stopCaching();
        }
    private:
        StoredForms* forms_;
    };

    // The model payload. A decompressed one stays valid until the next call.
    View payload(View stored) {
        if (feature_payload::compressed(stored) && resources_ && !decompression_) {
            decompression_ = resources_->tryReserve(ResourceKind::decompression,
                feature_payload::Decompressor::heapBytes() + feature_payload::sharedDecompressionBytes());
            if (!decompression_) throw ResourcePressure("Chart feature payload decompression");
        }
        try {
            return payloads_.load(stored);
        } catch (const std::runtime_error&) {
            // A frame rejected before the decoder exists leaves no decoder to charge.
            if (!payloads_.active()) decompression_.reset();
            invalidModel();
        }
    }

    // Decoded WKB like Statement::geometry. `dataset` and `ordinal` are the
    // record's columns. An edge-referenced record reads the edges it names
    // from the same connection, and so from the same read snapshot while
    // `row` is active. Restoring needs at most twice its WKB size.
    serde::Buffer geometry(const Statement& row, int index, int decodedSize, int owner, int dataset, int ordinal) {
        const auto stored = row.bytes(index);
        if (row.null(decodedSize) || row.integer(decodedSize) < 0 || stored.empty() ||
            stored.front() != packed_geometry::edgeMarker) return row.geometry(index, decodedSize, owner);
        const auto bytes = row.integer(decodedSize);
        if (bytes < 21 || bytes > static_cast<sqlite3_int64>(packed_geometry::maxBytes)) invalidModel();
        auto* db = sqlite3_db_handle(row.get());
        const auto id = row.integer(dataset);
        serde::Writer wkb(static_cast<std::size_t>(bytes));
        // The decoded edge points outlive this record only in a charged scan.
        const struct Trim {
            StoredForms& forms;
            ~Trim() {
                if (!forms.cacheCharged_ || forms.points_.capacity() > scratchPoints)
                    std::vector<packed_geometry::detail::Point>{}.swap(forms.points_);
            }
        } trim{*this};
        const auto edge = [&](std::int64_t target, std::size_t limit) { return this->edge(db, id, target, limit); };
        if (!packed_geometry::restoreEdges<true>(stored, row.integer(ordinal), edge, wkb) ||
            wkb.data().size() != static_cast<std::size_t>(bytes)) invalidModel();
        return std::move(wkb).take();
    }

private:
    // A charged scan keeps at most this many decoded edge points between
    // records. It charges them with its edge cache.
    static constexpr std::size_t scratchPoints = 4096;

    // Packed edges of one dataset, by ordinal. A full cache starts over.
    class EdgeCache {
    public:
        static constexpr std::size_t maxBytes = packed_geometry::EdgeIndex::maxBytes;
        static constexpr std::size_t maxEntries = 4096;
        static constexpr std::size_t heapBytes = maxBytes + 2 * maxEntries * 16;

        std::optional<View> find(sqlite3_int64 dataset, sqlite3_int64 ordinal) const {
            if (dataset != dataset_ || slots_.empty()) return std::nullopt;
            for (auto i = slot(ordinal);; i = (i + 1) & (slots_.size() - 1)) {
                if (slots_[i].ordinal < 0) return std::nullopt;
                if (slots_[i].ordinal == ordinal) return View(store_.data() + slots_[i].offset, slots_[i].size);
            }
        }
        void insert(sqlite3_int64 dataset, sqlite3_int64 ordinal, View packed) {
            if (packed.size() > packed_geometry::EdgeIndex::maxLineBytes) return;
            if (dataset != dataset_ || entries_ == maxEntries || store_.size() + packed.size() > maxBytes) {
                store_.clear();
                slots_.assign(2 * maxEntries, Slot{});
                entries_ = 0;
                dataset_ = dataset;
                store_.reserve(maxBytes);
            }
            auto i = slot(ordinal);
            while (slots_[i].ordinal >= 0) i = (i + 1) & (slots_.size() - 1);
            slots_[i] = {ordinal, static_cast<std::uint32_t>(store_.size()), static_cast<std::uint32_t>(packed.size())};
            store_.insert(store_.end(), packed.begin(), packed.end());
            ++entries_;
        }
        void release() { *this = {}; }
    private:
        struct Slot {
            sqlite3_int64 ordinal{-1};
            std::uint32_t offset{}, size{};
        };
        static_assert(sizeof(Slot) == 16);
        std::size_t slot(sqlite3_int64 ordinal) const {
            return static_cast<std::size_t>(static_cast<std::uint64_t>(ordinal) * 0x9e3779b97f4a7c15ULL >> 40) &
                   (slots_.size() - 1);
        }
        sqlite3_int64 dataset_{-1};
        std::vector<std::uint8_t> store_;
        std::vector<Slot> slots_;
        std::size_t entries_{};
    };
    static constexpr std::size_t cacheBytes =
        EdgeCache::heapBytes + scratchPoints * sizeof(packed_geometry::detail::Point);

    void stopCaching() {
        caching_ = false;
        cache_.release();
        std::vector<packed_geometry::detail::Point>{}.swap(points_);
        if (cacheCharged_ && charge_ && charge_->bytes() >= cacheBytes) charge_->shrink(charge_->bytes() - cacheBytes);
        cacheCharged_ = false;
        cacheRefused_ = false;
    }

    std::span<const packed_geometry::detail::Point> edge(sqlite3* db, sqlite3_int64 dataset, sqlite3_int64 ordinal,
                                                         std::size_t limit) {
        if (caching_) {
            if (const auto packed = cache_.find(dataset, ordinal)) {
                if (!packed_geometry::detail::line(*packed, points_, limit)) points_.clear();
                return points_;
            }
        }
        if (!edges_ || edgeDatabase_ != db) {
            edges_.reset();
            edges_.emplace(db, "SELECT record_kind, wkb_bytes, geometry FROM dataset_record "
                               "WHERE dataset_id = ?1 AND ordinal = ?2");
            edgeDatabase_ = db;
        }
        const auto& row = *edges_;
        // Leave the retained statement reset on every exit, without
        // replacing the error that ends the lookup.
        const struct Reset {
            const Statement& row;
            ~Reset() {
                sqlite3_reset(row.get());
                sqlite3_clear_bindings(row.get());
            }
        } reset{row};
        row.bind(1, dataset);
        row.bind(2, ordinal);
        if (!row.row() || recordKind(row.integer(0)) != RecordKind::spatial || row.null(1) || row.integer(1) <= 0)
            invalidModel();
        // A longer edge cannot belong to the line and is never decoded.
        const bool line = packed_geometry::detail::line(row.bytes(2), points_, limit);
        if (caching_ && !cacheRefused_) {
            if (!cacheCharged_) {
                cacheCharged_ = !charge_ || charge_->tryGrow(cacheBytes);
                cacheRefused_ = !cacheCharged_;
            }
            if (cacheCharged_) cache_.insert(dataset, ordinal, row.bytes(2));
        }
        if (!line) points_.clear();
        return points_;
    }

    ResourceManager* resources_;
    ResourceReservation* charge_;
    std::optional<ResourceReservation> decompression_;
    bool caching_{}, cacheCharged_{}, cacheRefused_{};
    EdgeCache cache_;
    feature_payload::Decompressor payloads_;
    std::optional<Statement> edges_;
    sqlite3* edgeDatabase_{};
    std::vector<packed_geometry::detail::Point> points_;
};

void decodeFields(ChartFeature& feature, View bytes, const ExtensionView& extensions, sqlite3_int64 workspace,
                  StoredForms& forms);

// The stored forms a store's schema admits. Compression and edge references
// also need the encoder's heap, so a writer can leave them out of one cell.
struct StoreForms {
    bool deriveBoundaries{}, packCollections{}, compress{};
};

} // namespace chart::feature_store_detail
